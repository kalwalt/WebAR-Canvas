#include "core/ARBaseApp.h"
#include "nft/ARNFTTracker.h"
#ifdef WEBAR_RENDERER_FILAMENT
#include "core/FilamentRenderer.h"
#include <filament/Box.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Scene.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <math/mat4.h>
#include <utils/EntityManager.h>
#ifdef WEBAR_CANVAS_GLTF
#include "core/ARModel.h"
#endif
#elif defined(WEBAR_RENDERER_SOKOL)
#include "core/SokolRenderer.h"
#endif

#include <emscripten.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string>

// Module.webarConfig, read without Embind: the page sets it before the module starts.
EM_JS_DEPS(webar_config, "$stringToNewUTF8,$UTF8ToString");

// A positive integer field (a JS number up to 16384), or fallback otherwise.
EM_JS(int, webar_config_int, (const char *key, int fallback), {
  var config = Module.webarConfig;
  if (!config || typeof config !== 'object') return fallback;
  var value = config[UTF8ToString(key)];
  return (typeof value === 'number' && Number.isInteger(value) && value > 0 && value <= 16384)
      ? value : fallback;
});

// An integer field in [1, 67108864] (e.g. a pixel count), or fallback otherwise.
EM_JS(double, webar_config_number, (const char *key, double fallback), {
  var config = Module.webarConfig;
  if (!config || typeof config !== 'object') return fallback;
  var value = config[UTF8ToString(key)];
  return (typeof value === 'number' && Number.isInteger(value) && value > 0 && value <= 67108864)
      ? value : fallback;
});

// A string field as a malloc'd UTF-8 copy, or null when it is missing or not a string.
EM_JS(char *, webar_config_string, (const char *key), {
  var config = Module.webarConfig;
  if (!config || typeof config !== 'object') return 0;
  var value = config[UTF8ToString(key)];
  return (typeof value === 'string') ? stringToNewUTF8(value) : 0;
});

// The markers array joined with newlines (strings only), or null when there is no array.
EM_JS(char *, webar_config_markers, (), {
  var config = Module.webarConfig;
  if (!config || typeof config !== 'object' || !Array.isArray(config.markers)) return 0;
  var list = config.markers.filter(function(m) { return typeof m === 'string'; });
  return stringToNewUTF8(list.join('\n'));
});

static void applyString(const char *key, std::string &field) {
  if (char *value = webar_config_string(key)) {
    field = value;
    std::free(value);
  }
}

void ARBaseApp::applyPageConfig(ARAppConfig &config) {
  applyString("canvasSelector", config.canvasSelector);
  applyString("cameraParamPath", config.cameraParamPath);
  config.videoWidth = webar_config_int("videoWidth", config.videoWidth);
  config.videoHeight = webar_config_int("videoHeight", config.videoHeight);
  if (char *fit = webar_config_string("fit")) {
    if (!parseFitMode(fit, config.fit)) {
      std::cerr << "Module.webarConfig.fit must be 'cover' or 'contain'; using "
                << (config.fit == ARFit::Cover ? "cover" : "contain") << std::endl;
    }
    std::free(fit);
  }
  config.maxBufferPixels = static_cast<long long>(webar_config_number(
      "maxBufferPixels", static_cast<double>(config.maxBufferPixels)));
  if (char *markers = webar_config_markers()) {
    config.markerPaths = parseMarkerList(markers);
    std::free(markers);
    if (config.markerPaths.empty()) {
      std::cerr << "Module.webarConfig.markers has no marker path: no marker will be tracked"
                << std::endl;
    }
  }
}

ARBaseApp::ARBaseApp() = default;

static ARBaseApp *gCurrentApp = nullptr;

ARBaseApp *ARBaseApp::current() { return gCurrentApp; }

int ARBaseApp::runApp(ARAppConfig config) {
  gCurrentApp = this;
  applyPageConfig(config);
  std::cout << "Initializing WebAR-Canvas with NFT..." << std::endl;
  if (!init(config)) {
    std::cerr << "Error during initialization" << std::endl;
    return 1;
  }
  installInputCallbacks(config.canvasSelector);
  run();
  return 0;
}

int ARBaseApp::loadModel(const std::string &path) {
#if defined(WEBAR_RENDERER_FILAMENT) && defined(WEBAR_CANVAS_GLTF)
  if (!getEngine() || !getScene()) return AR_MODEL_NOT_READY;
  if (!models) models = std::make_unique<ARModelLoader>(getEngine(), getScene());
  return models->load(path);
#else
  (void)path;
  return AR_MODEL_UNSUPPORTED;
#endif
}

// Exported to the page (EXPORTED_FUNCTIONS; call them with Module.ccall): a page can write a
// model into the file system (Module.FS_createDataFile) and load it into the running app.
extern "C" {
EMSCRIPTEN_KEEPALIVE int webar_load_model(const char *path) {
  ARBaseApp *app = ARBaseApp::current();
  return app ? app->loadModel(path ? path : "") : AR_MODEL_NOT_READY;
}

EMSCRIPTEN_KEEPALIVE int webar_place_model(int handle, int markerIndex, float sizeMm) {
#ifdef WEBAR_RENDERER_FILAMENT
  ARBaseApp *app = ARBaseApp::current();
  return (app && app->placeModelOnMarker(handle, markerIndex, sizeMm)) ? 1 : 0;
#else
  (void)handle;
  (void)markerIndex;
  (void)sizeMm;
  return 0;
#endif
}
}

// --- Meshes: the backend-neutral API (#13) ---

int ARBaseApp::addMesh(const ARMesh &mesh) {
  return meshRenderer ? meshRenderer->addMesh(mesh) : -1;
}

int ARBaseApp::addBox(float sizeX, float sizeY, float sizeZ, const float faceColors[6][4]) {
  return addMesh(makeBox(sizeX, sizeY, sizeZ, faceColors));
}

int ARBaseApp::addCube(float size, const float color[4]) {
  float faces[6][4];
  for (auto &face : faces) {
    for (int i = 0; i < 4; ++i) face[i] = color[i];
  }
  return addBox(size, size, size, faces);
}

int ARBaseApp::addPlane(float sizeX, float sizeY, const float color[4]) {
  return addMesh(makePlane(sizeX, sizeY, color));
}

int ARBaseApp::addSphere(float radius, const float color[4], int segments, int rings) {
  return addMesh(makeSphere(radius, segments, rings, color));
}

void ARBaseApp::attachMeshToMarker(int id, int markerIndex, ARAnchorOptions options) {
  if (id >= 0) meshAnchors.attach(id, markerIndex, options);
}

void ARBaseApp::setMeshLocalTransform(int id, const float transform[16]) {
  if (id < 0) return;
  meshAnchors.setLocal(id, transform);
  // Applied now, so a change made in update() is drawn in this frame (beforeUpdate() ran
  // before update()).
  float world[16];
  if (meshRenderer && meshAnchors.world(id, world)) meshRenderer->setMeshTransform(id, world);
}

void ARBaseApp::setMeshVisible(int id, bool visible) {
  if (meshRenderer) meshRenderer->setMeshVisible(id, visible);
}

void ARBaseApp::removeMesh(int id) {
  if (id < 0) return;
  meshAnchors.remove(id);
  if (meshRenderer) meshRenderer->removeMesh(id);
}

void ARBaseApp::beforeUpdate() {
  if (meshRenderer) {
    meshAnchors.update(
        isNewCameraFrame(),
        [this](int markerIndex, float pose[16], float &centerX, float &centerY) {
          const bool tracked = getMarkerPose(markerIndex, pose);
          if (tracked) {
            const NFTMarkerData marker = getNFTTracker()->getMarkerData(markerIndex);
            markerCenterMm(marker.width, marker.height, marker.dpi, centerX, centerY);
          }
          return tracked;
        },
        [this](int id, const float world[16]) { meshRenderer->setMeshTransform(id, world); });
  }
#ifdef WEBAR_RENDERER_FILAMENT
  updateEntityAnchors();
#endif
}

#ifdef WEBAR_RENDERER_FILAMENT
std::unique_ptr<IARRenderer> ARBaseApp::createRenderer() {
  auto backend = std::make_unique<FilamentRenderer>();
  filamentBackend = backend.get();
  meshRenderer = backend.get();
  return backend;
}

filament::Engine *ARBaseApp::getEngine() const { return filamentBackend ? filamentBackend->getEngine() : nullptr; }

filament::Scene *ARBaseApp::getScene() const { return filamentBackend ? filamentBackend->getScene() : nullptr; }

filament::Camera *ARBaseApp::getCamera() const { return filamentBackend ? filamentBackend->getCamera() : nullptr; }

void ARBaseApp::attachToMarker(utils::Entity entity, int markerIndex, ARAnchorOptions options) {
  detachFromMarker(entity);
  if (filament::Engine *engine = getEngine()) {
    auto &tcm = engine->getTransformManager();
    if (!tcm.hasComponent(entity)) tcm.create(entity);
    tcm.setTransform(tcm.getInstance(entity), filament::math::mat4f::scaling(0.0f)); // hidden
  }
  markerBindings.push_back({entity, markerIndex, ARAnchor(options)});
}

void ARBaseApp::detachFromMarker(utils::Entity entity) {
  markerBindings.erase(std::remove_if(markerBindings.begin(), markerBindings.end(),
                                      [entity](const MarkerBinding &b) { return b.entity == entity; }),
                       markerBindings.end());
}

void ARBaseApp::updateEntityAnchors() {
  filament::Engine *engine = getEngine();
  if (!engine || markerBindings.empty()) return;
  auto &tcm = engine->getTransformManager();
  const bool newFrame = isNewCameraFrame();
  for (MarkerBinding &binding : markerBindings) {
    // Poses change only on a new camera frame: keep the transform until then, so smoothing
    // does not depend on the display's frame rate.
    if (!newFrame && binding.updated) continue;
    binding.updated = true;
    float pose[16], anchored[16];
    const bool tracked = getMarkerPose(binding.markerIndex, pose);
    float centerX = 0.0f, centerY = 0.0f;
    if (tracked) {
      const NFTMarkerData marker = getNFTTracker()->getMarkerData(binding.markerIndex);
      markerCenterMm(marker.width, marker.height, marker.dpi, centerX, centerY);
    }
    binding.anchor.update(tracked, pose, centerX, centerY, anchored);
    auto instance = tcm.getInstance(binding.entity);
    if (!instance.isValid()) continue;
    if (!binding.anchor.visible()) {
      tcm.setTransform(instance, filament::math::mat4f::scaling(0.0f));
      continue;
    }
    filament::math::mat4f transform;
    for (int c = 0; c < 4; ++c) {
      for (int r = 0; r < 4; ++r) transform[c][r] = anchored[c * 4 + r];
    }
    tcm.setTransform(instance, transform);
  }
}

utils::Entity ARBaseApp::createMeshEntity(const ARMesh &mesh) {
  if (!filamentBackend) return utils::Entity();
  filament::VertexBuffer *vb = nullptr;
  filament::IndexBuffer *ib = nullptr;
  // The renderer owns the shared vertex-colour material; ARBaseApp owns these entities.
  const utils::Entity entity = filamentBackend->createVertexColorRenderable(mesh, vb, ib);
  if (!entity.isNull()) ownedMeshes.push_back({entity, vb, ib});
  return entity;
}

utils::Entity ARBaseApp::createBox(float sizeX, float sizeY, float sizeZ,
                                   const float faceColors[6][4]) {
  return createMeshEntity(makeBox(sizeX, sizeY, sizeZ, faceColors));
}

utils::Entity ARBaseApp::createCube(float size, const float color[4]) {
  float faces[6][4];
  for (auto &face : faces) {
    for (int i = 0; i < 4; ++i) face[i] = color[i];
  }
  return createMeshEntity(makeBox(size, size, size, faces));
}

utils::Entity ARBaseApp::createPlane(float sizeX, float sizeY, const float color[4]) {
  return createMeshEntity(makePlane(sizeX, sizeY, color));
}

utils::Entity ARBaseApp::createSphere(float radius, const float color[4], int segments,
                                      int rings) {
  return createMeshEntity(makeSphere(radius, segments, rings, color));
}

utils::Entity ARBaseApp::getModelEntity(int handle) const {
#ifdef WEBAR_CANVAS_GLTF
  return models ? models->root(handle) : utils::Entity();
#else
  (void)handle;
  return utils::Entity();
#endif
}

bool ARBaseApp::placeModelOnMarker(int handle, int markerIndex, float sizeMm) {
#ifdef WEBAR_CANVAS_GLTF
  filament::Engine *engine = getEngine();
  if (!engine || !models) return false;
  const utils::Entity root = models->root(handle);
  float lo[3], hi[3];
  if (root.isNull() || !models->bounds(handle, lo, hi)) return false;
  if (markerIndex < 0 || !getNFTTracker() || markerIndex >= getNFTTracker()->getMarkerCount()) {
    return false; // no such marker
  }
  const float extent = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
  const float s = extent > 0.0f ? sizeMm / extent : 1.0f;

  // One anchor per model, bound to the marker (re-bound if the model is placed again); the
  // model is its child. See AGENTS.md on parenting.
  auto &tcm = engine->getTransformManager();
  if (handle >= static_cast<int>(modelAnchors.size())) modelAnchors.resize(handle + 1);
  if (modelAnchors[handle].isNull()) modelAnchors[handle] = utils::EntityManager::get().create();
  const utils::Entity anchor = modelAnchors[handle];
  attachToMarker(anchor, markerIndex); // replaces an earlier binding of this anchor
  if (!tcm.hasComponent(root)) tcm.create(root);
  tcm.setParent(tcm.getInstance(root), tcm.getInstance(anchor));

  // Rotate +90 deg about x (glTF +Y up -> marker +Z up: (x, y, z) -> (x, -z, y)), scale, and
  // move the box's centre onto the marker's centre and its bottom onto the marker plane.
  using filament::math::float3;
  using filament::math::mat4f;
  const float3 offset = {-s * (lo[0] + hi[0]) * 0.5f, s * (lo[2] + hi[2]) * 0.5f, -s * lo[1]};
  const mat4f local = mat4f::translation(offset) * mat4f::scaling(s) *
                      mat4f::rotation(1.57079633f, float3{1.0f, 0.0f, 0.0f});
  tcm.setTransform(tcm.getInstance(root), local);
  return true;
#else
  (void)handle;
  (void)markerIndex;
  (void)sizeMm;
  return false;
#endif
}

void ARBaseApp::setModelVisible(int handle, bool visible) {
#ifdef WEBAR_CANVAS_GLTF
  if (models) models->setVisible(handle, visible);
#else
  (void)handle;
  (void)visible;
#endif
}

ARBaseApp::~ARBaseApp() {
  if (gCurrentApp == this) gCurrentApp = nullptr; // webar_* calls after this find no app
  filament::Engine *engine = getEngine();
  if (!engine) return;
  auto &tcm = engine->getTransformManager();
#ifdef WEBAR_CANVAS_GLTF
  models.reset(); // the assets go before the anchors they hang from
#endif
  for (const utils::Entity &anchor : modelAnchors) {
    if (anchor.isNull()) continue;
    detachFromMarker(anchor);
    if (tcm.hasComponent(anchor)) tcm.destroy(anchor);
    utils::EntityManager::get().destroy(anchor);
  }
  for (OwnedMesh &mesh : ownedMeshes) {
    if (filament::Scene *scene = getScene()) scene->remove(mesh.entity);
    engine->destroy(mesh.entity); // the renderable component
    if (tcm.hasComponent(mesh.entity)) tcm.destroy(mesh.entity);
    utils::EntityManager::get().destroy(mesh.entity);
    engine->destroy(mesh.vertices);
    engine->destroy(mesh.indices);
  }
  // The shared vertex-colour material is the renderer's: released after this, with it.
}
#elif defined(WEBAR_RENDERER_SOKOL)
std::unique_ptr<IARRenderer> ARBaseApp::createRenderer() {
  auto backend = std::make_unique<SokolRenderer>();
  meshRenderer = backend.get();
  return backend;
}

ARBaseApp::~ARBaseApp() {
  if (gCurrentApp == this) gCurrentApp = nullptr; // webar_* calls after this find no app
}
#else
#error "No rendering backend: set WEBAR_RENDERER (filament or sokol) in CMakeLists.txt."
#endif
