/* ============================================================================
 *  OSC2Gaze OpenXR API layer (Windows x64, C++17)
 *
 *  Exposes eye gaze data written by bridge/ into shared memory
 *  ("Local\OSC2GazeShm_v1", see shared/osc2gaze_shm.h) to any OpenXR
 *  application as the XR_EXT_eye_gaze_interaction extension.
 *
 *  Structure borrowed from the MIT-licensed reference API layer
 *  "openxr_oscclient" (XrApiLayer_ocseyefacetracking) by DragonDreams,
 *  https://github.com/DragonDreams/openxr_oscclient , but rewritten to be
 *  flat, table-based, and exception-safe:
 *
 *   - xrNegotiateLoaderApiLayerInterface  (loader negotiation, .def export)
 *   - xrCreateApiLayerInstance            (filter XR_EXT_eye_gaze_interaction
 *                                          out of the enabled extension list)
 *   - xrGetInstanceProcAddr               (dispatch to hooks / next layer)
 *   - xrGetSystemProperties               (fill supportsEyeGazeInteraction)
 *   - xrSuggestInteractionProfileBindings (intercept eye-gaze profile, never
 *                                          forwarded to the runtime)
 *   - xrCreateActionSpace / xrCreateReferenceSpace / xrDestroySpace
 *   - xrLocateSpace / xrLocateSpaces      (override gaze spaces per frame)
 *   - xrGetActionStatePose                (isActive from shared memory)
 *   - session / action / space bookkeeping so unknown or destroyed handles
 *     degrade safely (forward or XR_ERROR_HANDLE_INVALID)
 *
 *  Contract requirements:
 *   - every entry point is try/catch(...) guarded, returning
 *     XR_ERROR_RUNTIME_FAILURE instead of ever escaping into the app
 *   - instance/space/session/action tables are protected by std::mutex
 *     (LocateSpace runs on the render thread every frame)
 *   - when shared memory is missing, stale, or cfg ENABLED is unset:
 *     xrGetActionStatePose -> isActive = XR_FALSE,
 *     xrLocateSpace -> locationFlags = 0 and identity pose,
 *     so apps fall back to no-eye-tracking behaviour
 *   - logging to %LOCALAPPDATA%\OSC2Gaze\openxr_layer.log can never break
 *     functionality (see log.cpp)
 * ==========================================================================*/

#include <string.h>
#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include "gaze.h"
#include "log.h"

namespace osc2gaze {
namespace {

const char* const kLayerName = "XR_APILAYER_OSC2Gaze";
const char* const kExtEyeGaze = XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME;
const char* const kExtFace = XR_HTC_FACIAL_TRACKING_EXTENSION_NAME;

/* Extensions this layer provides itself (filtered out of the enabled list
 * before the request reaches the runtime, then handled locally). */
const char* const kOwnExtensions[] = {kExtEyeGaze, kExtFace};
const uint32_t kOwnExtensionCount = 2;

/* OpenXR interaction profile of the eye gaze extension. */
const char* const kPathProfileEyeGaze = "/interaction_profiles/ext/eye_gaze_interaction";
/* Spec pose input is /user/eyes_ext/input/gaze_ext/pose; also accept the
 * older "/user/eyes/..." spelling so lenient apps keep working. */
const char* const kPathGazeInputPrefix = "/user/eyes";

/* ------------------------------------------------------------------ state */

struct SpaceRec {
    XrSession session = XR_NULL_HANDLE;
    XrAction action = XR_NULL_HANDLE; /* != null for action spaces */
    bool isGaze = false;              /* action space of a gaze action */
    bool synthetic = false;           /* handle is our own token, not a runtime space */
};

/* Handed out when the runtime refuses xrCreateActionSpace for a gaze action
 * (it never saw the eye gaze profile bound). Only this layer resolves it. */
const uint64_t kSyntheticSpaceMagic = 0x4F534332475A5331ull; /* "OSC2GZS1" */
struct SyntheticSpace {
    uint64_t magic;
};

/* XR_HTC_facial_tracking is faked the same way: the runtime has no facial
 * tracker, so xrCreateFacialTrackerHTC hands out one of these tokens and only
 * this layer resolves name -> handle. */
const uint64_t kFacialTrackerMagic = 0x4F53433248415431ull; /* "OSC2HAT1" */
struct FacialTrackerRec {
    uint64_t magic = kFacialTrackerMagic;
    XrSession session = XR_NULL_HANDLE;
    XrFacialTrackingTypeHTC type = XR_FACIAL_TRACKING_TYPE_EYE_DEFAULT_HTC;
    uint32_t weightCount = 0;
};

struct InstanceRec {
    XrInstance nextInstance = XR_NULL_HANDLE;
    PFN_xrGetInstanceProcAddr nextGIPA = nullptr;
    XrPath pathProfileEyeGaze = XR_NULL_PATH;

    /* next-layer functions resolved once at instance creation */
    PFN_xrDestroyInstance destroyInstance = nullptr;
    PFN_xrGetSystemProperties getSystemProperties = nullptr;
    PFN_xrSuggestInteractionProfileBindings suggestBindings = nullptr;
    PFN_xrEnumerateInstanceExtensionProperties enumerateExtensions = nullptr; /* optional */
    PFN_xrCreateSession createSession = nullptr;
    PFN_xrDestroySession destroySession = nullptr;
    PFN_xrGetActionStatePose getActionStatePose = nullptr;
    PFN_xrLocateSpace locateSpace = nullptr;
    PFN_xrLocateSpaces locateSpaces = nullptr; /* optional (OpenXR >= 1.1) */
    PFN_xrCreateActionSpace createActionSpace = nullptr;
    PFN_xrCreateReferenceSpace createReferenceSpace = nullptr;
    PFN_xrDestroySpace destroySpace = nullptr;
    PFN_xrCreateActionSet createActionSet = nullptr;
    PFN_xrDestroyActionSet destroyActionSet = nullptr;
    PFN_xrCreateAction createAction = nullptr;
    PFN_xrDestroyAction destroyAction = nullptr;
    PFN_xrStringToPath stringToPath = nullptr;
    PFN_xrAttachSessionActionSets attachSessionActionSets = nullptr; /* optional */
    PFN_xrGetCurrentInteractionProfile getCurrentInteractionProfile = nullptr; /* optional */
    XrPath pathUserEyes = XR_NULL_PATH;

    /* bookkeeping (guarded by the global state mutex) */
    std::unordered_set<XrAction> gazeActions;
    std::unordered_map<XrAction, XrActionSet> actionToSet;
    std::unordered_set<XrActionSet> actionSets;
    std::unordered_set<XrSession> sessions;
    std::unordered_map<XrSpace, SpaceRec> spaces;
    std::unordered_map<XrSession, XrSpace> viewSpaces; /* our own VIEW space per session */
    std::unordered_map<XrFacialTrackerHTC, std::shared_ptr<FacialTrackerRec>>
        facialTrackers; /* fake XR_HTC_facial_tracking handles */
};

struct GlobalState {
    std::mutex mutex; /* protects everything below; LocateSpace-safe (tiny sections) */
    std::unordered_map<XrInstance, std::shared_ptr<InstanceRec>> instances;
};

GlobalState& State()
{
    static GlobalState s;
    return s;
}

/* Snapshot lookup helpers: they copy the shared_ptr out, so the hot paths
 * (LocateSpace / GetActionStatePose) never call next-layer functions while
 * holding the lock. */
std::shared_ptr<InstanceRec> FindByInstance(const XrInstance instance)
{
    std::lock_guard<std::mutex> guard(State().mutex);
    const auto it = State().instances.find(instance);
    return it != State().instances.end() ? it->second : nullptr;
}

std::shared_ptr<InstanceRec> FindByPredicate(
    const std::function<bool(const InstanceRec&)>& pred)
{
    std::lock_guard<std::mutex> guard(State().mutex);
    for (const auto& entry : State().instances) {
        if (pred(*entry.second)) {
            return entry.second;
        }
    }
    return nullptr;
}

std::shared_ptr<InstanceRec> FindFirst()
{
    std::lock_guard<std::mutex> guard(State().mutex);
    return State().instances.empty() ? nullptr : State().instances.begin()->second;
}

/* Any-instance lookups; fall back to the first instance like OLOT does. */
std::shared_ptr<InstanceRec> FindBySession(const XrSession session)
{
    std::shared_ptr<InstanceRec> rec = FindByPredicate(
        [session](const InstanceRec& r) { return r.sessions.count(session) != 0; });
    return rec ? rec : FindFirst();
}

bool IsGazeAction(const XrAction action, std::shared_ptr<InstanceRec>& outRec)
{
    outRec = FindByPredicate(
        [action](const InstanceRec& r) { return r.gazeActions.count(action) != 0; });
    return outRec != nullptr;
}

/* --------------------------------------------------------------- helpers */

bool GipaResolve(PFN_xrGetInstanceProcAddr gipa, const XrInstance instance,
                 const char* name, PFN_xrVoidFunction* out)
{
    return gipa != nullptr && instance != XR_NULL_HANDLE && name != nullptr &&
           out != nullptr && gipa(instance, name, out) == XR_SUCCESS && *out != nullptr;
}

void LogActiveTransition(const char* what, const bool active)
{
    static std::mutex s_mutex;
    static bool s_last = false;
    static uint64_t s_lastLogQpc = 0;
    static bool s_inited = false;

    const uint64_t now = Osc2GazeShmReader::now_qpc();
    try {
        std::lock_guard<std::mutex> guard(s_mutex);
        if (!s_inited) {
            s_inited = true;
            s_last = active;
            s_lastLogQpc = now;
            LogF("%s state -> %s", what, active ? "active" : "inactive");
            return;
        }
        if (active != s_last) {
            s_last = active;
            const double ms = (now != 0 && s_lastLogQpc != 0)
                                  ? Osc2GazeShmReader::ticks_to_ms(now - s_lastLogQpc)
                                  : 1e9;
            if (ms >= 2000.0) { /* throttle flapping */
                s_lastLogQpc = now;
                LogF("%s state -> %s", what, active ? "active" : "inactive");
            }
        }
    }
    catch (...) {
        /* logging only */
    }
}

void IdentityPose(XrPosef& pose)
{
    memset(&pose, 0, sizeof(pose));
    pose.orientation.w = 1.0f;
}

/* ------------------------------------------------------------- pose math */

XrVector3f RotateVec(const XrQuaternionf& q, const XrVector3f& v)
{
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {v.x + q.w * tx + (q.y * tz - q.z * ty),
            v.y + q.w * ty + (q.z * tx - q.x * tz),
            v.z + q.w * tz + (q.x * ty - q.y * tx)};
}

XrQuaternionf QuatMul(const XrQuaternionf& a, const XrQuaternionf& b)
{
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

/* a * b  (apply b first, then a) */
XrPosef PoseMul(const XrPosef& a, const XrPosef& b)
{
    XrPosef r;
    r.orientation = QuatMul(a.orientation, b.orientation);
    const XrVector3f bp = RotateVec(a.orientation, b.position);
    r.position = {a.position.x + bp.x, a.position.y + bp.y, a.position.z + bp.z};
    return r;
}

XrPosef PoseInvert(const XrPosef& a)
{
    XrPosef r;
    r.orientation = {-a.orientation.x, -a.orientation.y, -a.orientation.z, a.orientation.w};
    const XrVector3f p = RotateVec(r.orientation, a.position);
    r.position = {-p.x, -p.y, -p.z};
    return r;
}

/* A VIEW reference space we own, so head-local gaze can be converted into
 * whatever base space the app asked for (world/stage/local). Without this the
 * gaze would look "world locked" whenever baseSpace is not head-relative. */
XrSpace GetViewSpace(const std::shared_ptr<InstanceRec>& rec, const XrSession session);

/* Fill the gaze space location from shared memory; degenerates to
 * locationFlags=0 + identity pose when data is missing/stale/disabled. */
void FillGazeLocation(const XrTime time, XrSpaceLocation* location, const XrSpace baseSpace,
                      const std::shared_ptr<InstanceRec>& rec, const XrSession session)
{
    XrPosef pose;
    IdentityPose(pose);
    const bool active = Gaze().AcquireCenterPose(pose);
    if (active) {
        Gaze().StampHeartbeat();
        /* shared memory pose is head-local (VIEW); re-express it in baseSpace */
        if (rec && rec->locateSpace && session != XR_NULL_HANDLE && baseSpace != XR_NULL_HANDLE) {
            const XrSpace view = GetViewSpace(rec, session);
            if (view != XR_NULL_HANDLE && baseSpace != view) {
                XrSpaceLocation baseInView{XR_TYPE_SPACE_LOCATION};
                if (XR_SUCCEEDED(rec->locateSpace(baseSpace, view, time, &baseInView)) &&
                    (baseInView.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
                    (baseInView.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                    pose = PoseMul(PoseInvert(baseInView.pose), pose);
                }
            }
        }
    }
    LogActiveTransition("gaze", active);

    location->locationFlags = 0;
    location->pose = pose;
    if (active) {
        location->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                  XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
                                  XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                                  XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    }

    /* Structs chained to the output location. */
    for (XrBaseOutStructure* node = static_cast<XrBaseOutStructure*>(location->next);
         node != nullptr; node = static_cast<XrBaseOutStructure*>(node->next)) {
        switch (node->type) {
        case XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT: {
            /* Known limitation: approximated with the requested time. */
            auto* sampleTime = reinterpret_cast<XrEyeGazeSampleTimeEXT*>(node);
            sampleTime->time = time;
            break;
        }
        case XR_TYPE_SPACE_VELOCITY: {
            auto* velocity = reinterpret_cast<XrSpaceVelocity*>(node);
            velocity->linearVelocity = {0.0f, 0.0f, 0.0f};
            velocity->angularVelocity = {0.0f, 0.0f, 0.0f};
            velocity->velocityFlags = active
                                          ? (XR_SPACE_VELOCITY_LINEAR_VALID_BIT |
                                             XR_SPACE_VELOCITY_ANGULAR_VALID_BIT)
                                          : 0u;
            break;
        }
        default:
            break;
        }
    }
}

/* Same evaluation for the flat XrSpaceLocationData entries of
 * xrLocateSpaces (they carry no per-entry next chain). */
void FillGazeLocationData(XrSpaceLocationData* location, const XrTime time,
                          const XrSpace baseSpace, const std::shared_ptr<InstanceRec>& rec,
                          const XrSession session)
{
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    loc.pose.orientation.w = 1.0f;
    FillGazeLocation(time, &loc, baseSpace, rec, session);
    location->locationFlags = loc.locationFlags;
    location->pose = loc.pose;
}

/* Owned VIEW space: created lazily, destroyed with the session. */
XrSpace GetViewSpace(const std::shared_ptr<InstanceRec>& rec, const XrSession session)
{
    if (!rec || session == XR_NULL_HANDLE) {
        return XR_NULL_HANDLE;
    }
    {
        std::lock_guard<std::mutex> guard(State().mutex);
        const auto it = rec->viewSpaces.find(session);
        if (it != rec->viewSpaces.end()) {
            return it->second;
        }
    }
    if (!rec->createReferenceSpace) {
        return XR_NULL_HANDLE;
    }
    XrReferenceSpaceCreateInfo ci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    ci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    ci.poseInReferenceSpace.orientation.w = 1.0f;
    XrSpace view = XR_NULL_HANDLE;
    if (XR_FAILED(rec->createReferenceSpace(session, &ci, &view)) || view == XR_NULL_HANDLE) {
        LogF("xrCreateReferenceSpace(VIEW) failed: gaze stays head-local (world-locked look)");
        return XR_NULL_HANDLE;
    }
    {
        std::lock_guard<std::mutex> guard(State().mutex);
        rec->viewSpaces[session] = view;
    }
    LogF("owned VIEW space %p created for session %p", (void*)(uintptr_t)view,
         (void*)(uintptr_t)session);
    return view;
}

/* ------------------------------------------------------- entry functions */

XrResult XRAPI_PTR fxrGetSystemProperties(XrInstance instance, XrSystemId systemId,
                                          XrSystemProperties* properties);
XrResult XRAPI_PTR fxrSuggestInteractionProfileBindings(
    XrInstance instance, const XrInteractionProfileSuggestedBinding* suggestedBindings);
XrResult XRAPI_PTR fxrDestroyInstance(XrInstance instance);
XrResult XRAPI_PTR fxrCreateSession(XrInstance instance,
                                    const XrSessionCreateInfo* createInfo,
                                    XrSession* session);
XrResult XRAPI_PTR fxrDestroySession(XrSession session);
XrResult XRAPI_PTR fxrGetActionStatePose(XrSession session,
                                         const XrActionStateGetInfo* getInfo,
                                         XrActionStatePose* state);
XrResult XRAPI_PTR fxrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time,
                                  XrSpaceLocation* location);
XrResult XRAPI_PTR fxrLocateSpaces(XrSession session, const XrSpacesLocateInfo* locateInfo,
                                   XrSpaceLocations* spaceLocations);
XrResult XRAPI_PTR fxrCreateActionSpace(XrSession session,
                                        const XrActionSpaceCreateInfo* createInfo,
                                        XrSpace* space);
XrResult XRAPI_PTR fxrCreateReferenceSpace(XrSession session,
                                           const XrReferenceSpaceCreateInfo* createInfo,
                                           XrSpace* space);
XrResult XRAPI_PTR fxrDestroySpace(XrSpace space);
XrResult XRAPI_PTR fxrCreateActionSet(XrInstance instance,
                                      const XrActionSetCreateInfo* createInfo,
                                      XrActionSet* actionSet);
XrResult XRAPI_PTR fxrDestroyActionSet(XrActionSet actionSet);
XrResult XRAPI_PTR fxrCreateAction(XrActionSet actionSet,
                                   const XrActionCreateInfo* createInfo,
                                   XrAction* action);
XrResult XRAPI_PTR fxrDestroyAction(XrAction action);
XrResult XRAPI_PTR fxrAttachSessionActionSets(XrSession session,
                                             const XrSessionActionSetsAttachInfo* attachInfo);
XrResult XRAPI_PTR fxrGetCurrentInteractionProfile(XrSession session, XrPath topLevelUserPath,
                                                  XrInteractionProfileState* interactionProfile);
XrResult XRAPI_PTR fxrEnumerateInstanceExtensionProperties(const char* layerName,
                                                           uint32_t propertyCapacityInput,
                                                           uint32_t* propertyCountOutput,
                                                           XrExtensionProperties* properties);
XrResult XRAPI_PTR fxrCreateFacialTrackerHTC(XrSession session,
                                            const XrFacialTrackerCreateInfoHTC* createInfo,
                                            XrFacialTrackerHTC* facialTracker);
XrResult XRAPI_PTR fxrDestroyFacialTrackerHTC(XrFacialTrackerHTC facialTracker);
XrResult XRAPI_PTR fxrGetFacialExpressionsHTC(XrFacialTrackerHTC facialTracker,
                                             XrFacialExpressionsHTC* facialExpressions);
XrResult XRAPI_PTR Layer_CreateApiLayerInstance(const XrInstanceCreateInfo* info,
                                                const XrApiLayerCreateInfo* apiLayerInfo,
                                                XrInstance* instance);

XrResult XRAPI_PTR Layer_GetInstanceProcAddr(XrInstance instance, const char* name,
                                              PFN_xrVoidFunction* function)
{
    try {
        LogInit();
        if (name == nullptr || function == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        *function = nullptr;

        /* Global functions (queried with a null instance by the loader). */
        if (instance == XR_NULL_HANDLE) {
            if (strcmp(name, "xrEnumerateInstanceExtensionProperties") == 0) {
                *function = reinterpret_cast<PFN_xrVoidFunction>(
                    &fxrEnumerateInstanceExtensionProperties);
                return XR_SUCCESS;
            }
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }

        const std::shared_ptr<InstanceRec> rec = FindByInstance(instance);
        if (!rec) {
            return XR_ERROR_HANDLE_INVALID;
        }

        struct Entry {
            const char* name;
            PFN_xrVoidFunction fn;
        };
        const Entry entries[] = {
            {"xrGetSystemProperties",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrGetSystemProperties)},
            {"xrSuggestInteractionProfileBindings",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrSuggestInteractionProfileBindings)},
            {"xrDestroyInstance", reinterpret_cast<PFN_xrVoidFunction>(&fxrDestroyInstance)},
            {"xrCreateSession", reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateSession)},
            {"xrDestroySession", reinterpret_cast<PFN_xrVoidFunction>(&fxrDestroySession)},
            {"xrGetActionStatePose", reinterpret_cast<PFN_xrVoidFunction>(&fxrGetActionStatePose)},
            {"xrLocateSpace", reinterpret_cast<PFN_xrVoidFunction>(&fxrLocateSpace)},
            {"xrLocateSpaces", reinterpret_cast<PFN_xrVoidFunction>(&fxrLocateSpaces)},
            {"xrCreateActionSpace", reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateActionSpace)},
            {"xrCreateReferenceSpace",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateReferenceSpace)},
            {"xrDestroySpace", reinterpret_cast<PFN_xrVoidFunction>(&fxrDestroySpace)},
            {"xrCreateActionSet", reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateActionSet)},
            {"xrDestroyActionSet", reinterpret_cast<PFN_xrVoidFunction>(&fxrDestroyActionSet)},
            {"xrCreateAction", reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateAction)},
            {"xrDestroyAction", reinterpret_cast<PFN_xrVoidFunction>(&fxrDestroyAction)},
            {"xrAttachSessionActionSets",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrAttachSessionActionSets)},
            {"xrGetCurrentInteractionProfile",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrGetCurrentInteractionProfile)},
            {"xrEnumerateInstanceExtensionProperties",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrEnumerateInstanceExtensionProperties)},
            {"xrCreateFacialTrackerHTC",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateFacialTrackerHTC)},
            {"xrDestroyFacialTrackerHTC",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrDestroyFacialTrackerHTC)},
            {"xrGetFacialExpressionsHTC",
             reinterpret_cast<PFN_xrVoidFunction>(&fxrGetFacialExpressionsHTC)},
        };
        for (const Entry& entry : entries) {
            if (strcmp(name, entry.name) == 0) {
                *function = entry.fn;
                /* Forensic marker: if the app asks for one of these and the
                 * matching "handed out" line appears but the actual call never
                 * reaches us, an outer API layer consumed it. */
                if (entry.fn == reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateActionSpace) ||
                    entry.fn == reinterpret_cast<PFN_xrVoidFunction>(&fxrLocateSpace) ||
                    entry.fn == reinterpret_cast<PFN_xrVoidFunction>(&fxrGetActionStatePose) ||
                    entry.fn == reinterpret_cast<PFN_xrVoidFunction>(&fxrCreateAction)) {
                    LogF("GIPA: handed out %s", name);
                }
                return XR_SUCCESS;
            }
        }

        return rec->nextGIPA(rec->nextInstance, name, function);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult Layer_EnumerateExtensionsImpl(const char* layerName,
                                       const uint32_t propertyCapacityInput,
                                       uint32_t* propertyCountOutput,
                                       XrExtensionProperties* properties)
{
    if (propertyCountOutput == nullptr) {
        return XR_ERROR_VALIDATION_FAILURE;
    }

    /* Another layer (or a bogus name) is being queried: our contribution is empty. */
    if (layerName != nullptr && strcmp(layerName, kLayerName) != 0) {
        *propertyCountOutput = 0;
        return XR_SUCCESS;
    }

    const char* const names[] = {XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,
                                XR_HTC_FACIAL_TRACKING_EXTENSION_NAME};
    const uint32_t specVersions[] = {XR_EXT_eye_gaze_interaction_SPEC_VERSION,
                                     XR_HTC_facial_tracking_SPEC_VERSION};

    auto fill = [&](uint32_t index, XrExtensionProperties& prop) {
        memset(&prop, 0, sizeof(prop));
        prop.type = XR_TYPE_EXTENSION_PROPERTIES;
        prop.extensionVersion = specVersions[index];
        strncpy(prop.extensionName, names[index], XR_MAX_EXTENSION_NAME_SIZE - 1);
        prop.extensionName[XR_MAX_EXTENSION_NAME_SIZE - 1] = '\0';
    };

    /* This layer alone: exactly the extensions we provide. */
    if (layerName != nullptr) {
        if (propertyCapacityInput == 0) {
            *propertyCountOutput = kOwnExtensionCount;
            return XR_SUCCESS;
        }
        if (propertyCapacityInput < kOwnExtensionCount) {
            *propertyCountOutput = kOwnExtensionCount;
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        if (properties == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        for (uint32_t i = 0; i < kOwnExtensionCount; ++i) {
            fill(i, properties[i]);
        }
        *propertyCountOutput = kOwnExtensionCount;
        return XR_SUCCESS;
    }

    /* Full enumeration (layerName == NULL): next layer's list + ours. */
    std::shared_ptr<InstanceRec> rec = FindFirst();
    if (!rec || !rec->enumerateExtensions) {
        return XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    if (propertyCapacityInput == 0) {
        uint32_t nextCount = 0;
        const XrResult res = rec->enumerateExtensions(nullptr, 0, &nextCount, nullptr);
        if (XR_FAILED(res)) {
            return res;
        }
        /* The runtime may already provide some of ours; the fill pass resolves
         * the exact count. */
        *propertyCountOutput = nextCount + kOwnExtensionCount;
        return XR_SUCCESS;
    }

    if (properties == nullptr) {
        return XR_ERROR_VALIDATION_FAILURE;
    }

    uint32_t nextCount = propertyCapacityInput;
    const XrResult res = rec->enumerateExtensions(nullptr, propertyCapacityInput, &nextCount,
                                                  properties);
    if (XR_FAILED(res)) {
        if (res == XR_ERROR_SIZE_INSUFFICIENT) {
            *propertyCountOutput = nextCount + kOwnExtensionCount;
        }
        return res;
    }

    uint32_t out = nextCount;
    for (uint32_t i = 0; i < kOwnExtensionCount; ++i) {
        bool duplicate = false;
        for (uint32_t j = 0; j < nextCount; ++j) {
            if (strcmp(properties[j].extensionName, names[i]) == 0) {
                duplicate = true; /* runtime already provides it */
                break;
            }
        }
        if (duplicate) continue;
        if (out >= propertyCapacityInput) {
            *propertyCountOutput = out + 1;
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        fill(i, properties[out]);
        ++out;
    }
    *propertyCountOutput = out;
    return XR_SUCCESS;
}

XrResult XRAPI_PTR fxrAttachSessionActionSets(XrSession session,
                                             const XrSessionActionSetsAttachInfo* attachInfo)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec || !rec->attachSessionActionSets) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrResult res = rec->attachSessionActionSets(session, attachInfo);
        LogF("xrAttachSessionActionSets: %u action set(s) -> %d",
             attachInfo ? (unsigned)attachInfo->countActionSets : 0u, (int)res);
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrGetCurrentInteractionProfile(XrSession session, XrPath topLevelUserPath,
                                                   XrInteractionProfileState* interactionProfile)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (interactionProfile != nullptr && rec->pathUserEyes != XR_NULL_PATH &&
            topLevelUserPath == rec->pathUserEyes && rec->pathProfileEyeGaze != XR_NULL_PATH) {
            /* /user/eyes_ext is served by this layer: report the eye gaze profile
             * as the current one so apps that gate on it behave. */
            interactionProfile->interactionProfile = rec->pathProfileEyeGaze;
            LogF("xrGetCurrentInteractionProfile: /user/eyes_ext -> eye gaze profile");
            return XR_SUCCESS;
        }
        if (!rec->getCurrentInteractionProfile) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        return rec->getCurrentInteractionProfile(session, topLevelUserPath, interactionProfile);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrEnumerateInstanceExtensionProperties(const char* layerName,
                                                           const uint32_t propertyCapacityInput,
                                                           uint32_t* propertyCountOutput,
                                                           XrExtensionProperties* properties)
{
    try {
        LogInit();
        return Layer_EnumerateExtensionsImpl(layerName, propertyCapacityInput,
                                             propertyCountOutput, properties);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR Layer_CreateApiLayerInstance(const XrInstanceCreateInfo* info,
                                                const XrApiLayerCreateInfo* apiLayerInfo,
                                                XrInstance* instance)
{
    try {
        LogInit();
        if (info == nullptr || apiLayerInfo == nullptr || instance == nullptr ||
            apiLayerInfo->nextInfo == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (apiLayerInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO ||
            apiLayerInfo->structVersion != XR_API_LAYER_CREATE_INFO_STRUCT_VERSION ||
            apiLayerInfo->nextInfo->structType !=
                XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO ||
            apiLayerInfo->nextInfo->structVersion != XR_API_LAYER_NEXT_INFO_STRUCT_VERSION) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        const PFN_xrGetInstanceProcAddr nextGIPA = apiLayerInfo->nextInfo->nextGetInstanceProcAddr;
        const PFN_xrCreateApiLayerInstance nextCreate =
            apiLayerInfo->nextInfo->nextCreateApiLayerInstance;
        if (nextGIPA == nullptr || nextCreate == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        /* Filter the extensions this layer provides itself out of the enabled
         * list; the runtime most likely does not know them and would reject
         * instance creation (same trick as OLOT). That is XR_EXT_eye_gaze_interaction
         * and XR_HTC_facial_tracking, both fed from the bridge's shared memory. */
        bool requestedGaze = false;
        std::vector<const char*> filtered;
        filtered.reserve(info->enabledExtensionCount);
        for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
            const char* ext = info->enabledExtensionNames[i];
            bool ours = false;
            for (uint32_t k = 0; k < kOwnExtensionCount; ++k) {
                if (ext != nullptr && strcmp(ext, kOwnExtensions[k]) == 0) {
                    ours = true;
                    if (k == 0) requestedGaze = true;
                    break;
                }
            }
            if (ours) continue;
            filtered.push_back(ext);
        }

        XrInstanceCreateInfo subInfo = *info;
        subInfo.enabledExtensionCount = static_cast<uint32_t>(filtered.size());
        subInfo.enabledExtensionNames = filtered.empty() ? nullptr : filtered.data();

        /* 转发给下一层时必须把 nextInfo 前进一格（loader 的契约）：apiLayerInfo->nextInfo
         * 描述的是「本层的下一层」，下一层拿到的必须是指向它自己的下一个的条目
         * （apiLayerInfo->nextInfo->next）。直接原样转发会让下一层看到指向它自己的
         * nextCreateApiLayerInstance —— 它要么递归调自己，要么校验失败返回
         * XR_ERROR_INITIALIZATION_FAILED(-6)。排在最底层时 next 为 nullptr、终结器忽略
         * 这个参数，所以以前没暴露。vectorxr 与 mbucchia 的层都是这么写的。 */
        XrApiLayerCreateInfo nextLayerInfo = *apiLayerInfo;
        nextLayerInfo.nextInfo = apiLayerInfo->nextInfo->next;

        XrInstance nextInstance = XR_NULL_HANDLE;
        const XrResult res = nextCreate(&subInfo, &nextLayerInfo, &nextInstance);
        if (XR_FAILED(res)) {
            LogF("xrCreateApiLayerInstance: next layer/runtime failed with %d", (int)res);
            return res;
        }
        *instance = nextInstance; /* pass the real handle through */

        auto rec = std::make_shared<InstanceRec>();
        rec->nextInstance = nextInstance;
        rec->nextGIPA = nextGIPA;

        bool ok = true;
        PFN_xrVoidFunction* slots[] = {
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->destroyInstance),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->getSystemProperties),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->suggestBindings),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->createSession),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->destroySession),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->getActionStatePose),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->locateSpace),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->createActionSpace),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->createReferenceSpace),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->destroySpace),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->createActionSet),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->destroyActionSet),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->createAction),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->destroyAction),
            reinterpret_cast<PFN_xrVoidFunction*>(&rec->stringToPath),
        };
        const char* names[] = {
            "xrDestroyInstance",
            "xrGetSystemProperties",
            "xrSuggestInteractionProfileBindings",
            "xrCreateSession",
            "xrDestroySession",
            "xrGetActionStatePose",
            "xrLocateSpace",
            "xrCreateActionSpace",
            "xrCreateReferenceSpace",
            "xrDestroySpace",
            "xrCreateActionSet",
            "xrDestroyActionSet",
            "xrCreateAction",
            "xrDestroyAction",
            "xrStringToPath",
        };
        for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i) {
            if (!GipaResolve(nextGIPA, nextInstance, names[i], slots[i])) {
                LogF("xrCreateApiLayerInstance: could not resolve %s from next layer", names[i]);
                ok = false;
            }
        }
        /* optional */
        (void)GipaResolve(nextGIPA, nextInstance, "xrEnumerateInstanceExtensionProperties",
                          reinterpret_cast<PFN_xrVoidFunction*>(&rec->enumerateExtensions));
        (void)GipaResolve(nextGIPA, nextInstance, "xrLocateSpaces",
                          reinterpret_cast<PFN_xrVoidFunction*>(&rec->locateSpaces));
        (void)GipaResolve(nextGIPA, nextInstance, "xrAttachSessionActionSets",
                          reinterpret_cast<PFN_xrVoidFunction*>(&rec->attachSessionActionSets));
        (void)GipaResolve(nextGIPA, nextInstance, "xrGetCurrentInteractionProfile",
                          reinterpret_cast<PFN_xrVoidFunction*>(&rec->getCurrentInteractionProfile));

        if (!ok) {
            LogF("instance creation aborted (missing next functions)");
            rec->destroyInstance(rec->nextInstance);
            return XR_ERROR_RUNTIME_FAILURE;
        }

        if (rec->stringToPath) {
            const XrResult r1 =
                rec->stringToPath(rec->nextInstance, kPathProfileEyeGaze, &rec->pathProfileEyeGaze);
            const XrResult r2 =
                rec->stringToPath(rec->nextInstance, "/user/eyes_ext", &rec->pathUserEyes);
            LogF("paths: profile=%llu (res=%d) /user/eyes_ext=%llu (res=%d)",
                 (unsigned long long)rec->pathProfileEyeGaze, (int)r1,
                 (unsigned long long)rec->pathUserEyes, (int)r2);
        }

        LogF("xrCreateApiLayerInstance: app \"%s\" | eye gaze requested=%d | "
             "%u extension(s) passed through",
             info->applicationInfo.applicationName, requestedGaze ? 1 : 0,
             (unsigned)subInfo.enabledExtensionCount);

        std::lock_guard<std::mutex> guard(State().mutex);
        State().instances[nextInstance] = rec;
        return XR_SUCCESS;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

/* ------------------------------------------------------------- hook impls */

XrResult XRAPI_PTR fxrGetSystemProperties(XrInstance instance, XrSystemId systemId,
                                          XrSystemProperties* properties)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindByInstance(instance);
        if (!rec || !rec->getSystemProperties) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrResult res = rec->getSystemProperties(rec->nextInstance, systemId, properties);
        if (XR_SUCCEEDED(res) && properties != nullptr) {
            /* Claim eye gaze support for this system; the app reads the struct
             * it chained itself (we never append structs to its memory). */
            for (XrBaseOutStructure* node = static_cast<XrBaseOutStructure*>(properties->next);
                 node != nullptr; node = static_cast<XrBaseOutStructure*>(node->next)) {
                if (node->type == XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT) {
                    auto* gazeProps =
                        reinterpret_cast<XrSystemEyeGazeInteractionPropertiesEXT*>(node);
                    gazeProps->supportsEyeGazeInteraction = XR_TRUE;
                }
                if (node->type == XR_TYPE_SYSTEM_FACIAL_TRACKING_PROPERTIES_HTC) {
                    /* The runtime has no facial tracker; the bridge feeds ours. */
                    auto* faceProps = reinterpret_cast<XrSystemFacialTrackingPropertiesHTC*>(node);
                    faceProps->supportEyeFacialTracking = XR_TRUE;
                    faceProps->supportLipFacialTracking = XR_TRUE;
                }
            }
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

/* ------------------------------------------------- XR_HTC_facial_tracking
 * The runtime has no facial tracker, so the handles we hand out are our own
 * tokens ({FacialTrackerRec} pointers, only valid inside this layer) and the
 * weights come from the bridge through shared/osc2gaze_face.h.
 */

XrResult XRAPI_PTR fxrCreateFacialTrackerHTC(XrSession session,
                                            const XrFacialTrackerCreateInfoHTC* createInfo,
                                            XrFacialTrackerHTC* facialTracker)
{
    try {
        LogInit();
        if (createInfo == nullptr || facialTracker == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec) {
            return XR_ERROR_HANDLE_INVALID;
        }
        uint32_t count = 0;
        if (createInfo->facialTrackingType == XR_FACIAL_TRACKING_TYPE_EYE_DEFAULT_HTC) {
            count = OSC2GAZE_FACE_EYE_COUNT;
        }
        else if (createInfo->facialTrackingType == XR_FACIAL_TRACKING_TYPE_LIP_DEFAULT_HTC) {
            count = OSC2GAZE_FACE_LIP_COUNT;
        }
        else {
            LogF("xrCreateFacialTrackerHTC: unknown tracking type %d",
                 (int)createInfo->facialTrackingType);
            return XR_ERROR_VALIDATION_FAILURE;
        }

        auto tracker = std::make_shared<FacialTrackerRec>();
        tracker->session = session;
        tracker->type = createInfo->facialTrackingType;
        tracker->weightCount = count;
        const XrFacialTrackerHTC handle =
            reinterpret_cast<XrFacialTrackerHTC>(const_cast<FacialTrackerRec*>(tracker.get()));
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            rec->facialTrackers[handle] = tracker;
        }
        *facialTracker = handle;
        LogF("xrCreateFacialTrackerHTC: %s tracker (%u weights) -> %p",
             count == OSC2GAZE_FACE_EYE_COUNT ? "eye" : "lip", (unsigned)count,
             (void*)(uintptr_t)handle);
        return XR_SUCCESS;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrDestroyFacialTrackerHTC(XrFacialTrackerHTC facialTracker)
{
    try {
        LogInit();
        bool removed = false;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (auto& entry : State().instances) {
                auto it = entry.second->facialTrackers.find(facialTracker);
                if (it != entry.second->facialTrackers.end()) {
                    entry.second->facialTrackers.erase(it);
                    removed = true;
                    break;
                }
            }
        }
        if (removed) {
            LogF("xrDestroyFacialTrackerHTC: %p", (void*)(uintptr_t)facialTracker);
        }
        return removed ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrGetFacialExpressionsHTC(XrFacialTrackerHTC facialTracker,
                                             XrFacialExpressionsHTC* facialExpressions)
{
    try {
        LogInit();
        if (facialExpressions == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::shared_ptr<FacialTrackerRec> tracker;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (const auto& entry : State().instances) {
                const auto it = entry.second->facialTrackers.find(facialTracker);
                if (it != entry.second->facialTrackers.end()) {
                    tracker = it->second;
                    break;
                }
            }
        }
        if (!tracker) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (facialExpressions->expressionCount < tracker->weightCount) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        if (facialExpressions->expressionWeightings == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        OSC2GazeFaceSample sample;
        const bool live = osc2gaze::Face().Acquire(sample);
        const uint32_t count = tracker->weightCount;
        const uint32_t offset = tracker->type == XR_FACIAL_TRACKING_TYPE_EYE_DEFAULT_HTC
                                    ? 0u
                                    : OSC2GAZE_FACE_EYE_COUNT;
        for (uint32_t i = 0; i < count; ++i) {
            facialExpressions->expressionWeightings[i] =
                live ? sample.weights[offset + i] : 0.0f;
        }
        /* sampleTime lives in the runtime's clock domain, which a layer cannot
         * produce; apps that need it pair this with their own frame timing. */
        facialExpressions->sampleTime = 0;
        facialExpressions->isActive = live ? XR_TRUE : XR_FALSE;
        return XR_SUCCESS;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrSuggestInteractionProfileBindings(
    XrInstance instance, const XrInteractionProfileSuggestedBinding* suggestedBindings)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindByInstance(instance);
        if (!rec || !rec->suggestBindings) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (suggestedBindings == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        /* The eye gaze interaction profile is ours; the runtime would reject
         * it as unknown. Register the bound pose actions and succeed locally. */
        LogF("xrSuggestInteractionProfileBindings: incoming profile=%llu ours=%llu",
             (unsigned long long)suggestedBindings->interactionProfile,
             (unsigned long long)rec->pathProfileEyeGaze);
        if (rec->pathProfileEyeGaze != XR_NULL_PATH &&
            suggestedBindings->interactionProfile == rec->pathProfileEyeGaze) {
            std::lock_guard<std::mutex> guard(State().mutex);
            rec->gazeActions.clear();
            uint32_t registered = 0;
            for (uint32_t i = 0; i < suggestedBindings->countSuggestedBindings; ++i) {
                const XrActionSuggestedBinding& binding = suggestedBindings->suggestedBindings[i];
                rec->gazeActions.insert(binding.action);
                ++registered; /* lenient: track all bindings of this profile */
            }
            LogF("xrSuggestInteractionProfileBindings: eye gaze profile, %u action(s) bound",
                 (unsigned)registered);
            return XR_SUCCESS;
        }

        /* Any other interaction profile is the runtime's business. */
        return rec->suggestBindings(rec->nextInstance, suggestedBindings);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrDestroyInstance(XrInstance instance)
{
    std::shared_ptr<InstanceRec> rec;
    try {
        LogInit();
        rec = FindByInstance(instance);
        if (!rec || !rec->destroyInstance) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrResult res = rec->destroyInstance(rec->nextInstance);
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            State().instances.erase(instance);
        }
        LogF("xrDestroyInstance: %s", XR_SUCCEEDED(res) ? "ok" : "returned failure");
        return res;
    }
    catch (...) {
        try {
            std::lock_guard<std::mutex> guard(State().mutex);
            State().instances.erase(instance);
        }
        catch (...) {
        }
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrCreateSession(XrInstance instance,
                                    const XrSessionCreateInfo* createInfo, XrSession* session)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindByInstance(instance);
        if (!rec || !rec->createSession) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (session == nullptr || createInfo == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        const XrResult res = rec->createSession(rec->nextInstance, createInfo, session);
        if (XR_SUCCEEDED(res)) {
            std::lock_guard<std::mutex> guard(State().mutex);
            rec->sessions.insert(*session);
            LogF("xrCreateSession: session %p", (void*)(uintptr_t)*session);
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrDestroySession(XrSession session)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec || !rec->destroySession) {
            return XR_ERROR_HANDLE_INVALID;
        }
        /* Our owned VIEW space belongs to this session: destroy it first. */
        XrSpace view = XR_NULL_HANDLE;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            const auto it = rec->viewSpaces.find(session);
            if (it != rec->viewSpaces.end()) {
                view = it->second;
                rec->viewSpaces.erase(it);
            }
        }
        if (view != XR_NULL_HANDLE && rec->destroySpace) {
            rec->destroySpace(view);
        }
        const XrResult res = rec->destroySession(session);
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            rec->sessions.erase(session);
            for (auto it = rec->facialTrackers.begin(); it != rec->facialTrackers.end();) {
                if (it->second && it->second->session == session) {
                    it = rec->facialTrackers.erase(it);
                }
                else {
                    ++it;
                }
            }
            for (auto it = rec->spaces.begin(); it != rec->spaces.end();) {
                if (it->second.session == session) {
                    it = rec->spaces.erase(it);
                } else {
                    ++it;
                }
            }
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrGetActionStatePose(XrSession session,
                                         const XrActionStateGetInfo* getInfo,
                                         XrActionStatePose* state)
{
    try {
        LogInit();
        if (getInfo == nullptr || state == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::shared_ptr<InstanceRec> rec;
        if (IsGazeAction(getInfo->action, rec)) {
            /* Our action: answer from shared memory, never ask the runtime
             * (it does not know the eye gaze binding). */
            XrPosef pose;
            const bool active = Gaze().AcquireCenterPose(pose);
            if (active) {
                Gaze().StampHeartbeat();
            }
            LogActiveTransition("gaze", active);

            state->type = XR_TYPE_ACTION_STATE_POSE;
            state->isActive = active ? XR_TRUE : XR_FALSE;
            return XR_SUCCESS;
        }

        rec = FindBySession(session);
        if (!rec || !rec->getActionStatePose) {
            return XR_ERROR_HANDLE_INVALID;
        }
        return rec->getActionStatePose(session, getInfo, state);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time,
                                  XrSpaceLocation* location)
{
    try {
        LogInit();
        if (location == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::shared_ptr<InstanceRec> rec;
        SpaceRec spaceRec;
        bool found = false;
        bool promoted = false;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (const auto& entry : State().instances) {
                const auto it = entry.second->spaces.find(space);
                if (it != entry.second->spaces.end()) {
                    rec = entry.second;
                    spaceRec = it->second;
                    /* Late check: some apps create the action space before they
                     * suggest the eye gaze profile, so the "isGaze" flag captured
                     * at creation time can be stale. Re-evaluate here. */
                    if (!spaceRec.isGaze && spaceRec.action != XR_NULL_HANDLE &&
                        entry.second->gazeActions.count(spaceRec.action) != 0) {
                        spaceRec.isGaze = true;
                        it->second.isGaze = true;
                        promoted = true;
                    }
                    found = true;
                    break;
                }
            }
        }
        if (promoted) {
            LogF("xrLocateSpace: late-bound gaze space %p promoted", (void*)(uintptr_t)space);
        }

        if (found && spaceRec.isGaze) {
            /* Per-frame override; never forwards to the runtime. */
            FillGazeLocation(time, location, baseSpace, rec, spaceRec.session);
            return XR_SUCCESS;
        }

        if (!rec) {
            rec = FindFirst();
        }
        if (!rec || !rec->locateSpace) {
            return XR_ERROR_HANDLE_INVALID;
        }
        return rec->locateSpace(space, baseSpace, time, location);
    }
    catch (...) {
        /* Never let an internal error escape on the render thread. */
        try {
            if (location != nullptr) {
                location->locationFlags = 0;
                IdentityPose(location->pose);
            }
        }
        catch (...) {
        }
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrLocateSpaces(XrSession session, const XrSpacesLocateInfo* locateInfo,
                                   XrSpaceLocations* spaceLocations)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec || !rec->locateSpaces) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (locateInfo == nullptr || spaceLocations == nullptr || spaceLocations->locations == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        /* A batch containing one of our synthetic tokens cannot be handed to the
         * runtime; resolve every entry through our own dispatch instead. */
        bool hasSynthetic = false;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (uint32_t i = 0; i < locateInfo->spaceCount; ++i) {
                const auto it = rec->spaces.find(locateInfo->spaces[i]);
                if (it != rec->spaces.end() && it->second.synthetic) {
                    hasSynthetic = true;
                    break;
                }
            }
        }
        if (hasSynthetic) {
            const uint32_t count = locateInfo->spaceCount < spaceLocations->locationCount
                                       ? locateInfo->spaceCount
                                       : spaceLocations->locationCount;
            for (uint32_t i = 0; i < count; ++i) {
                XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
                loc.pose.orientation.w = 1.0f;
                const XrResult r = fxrLocateSpace(locateInfo->spaces[i], locateInfo->baseSpace,
                                                  locateInfo->time, &loc);
                spaceLocations->locations[i].locationFlags = XR_SUCCEEDED(r) ? loc.locationFlags : 0;
                spaceLocations->locations[i].pose = loc.pose;
            }
            return XR_SUCCESS;
        }

        const XrResult res = rec->locateSpaces(session, locateInfo, spaceLocations);
        if (XR_SUCCEEDED(res) && locateInfo != nullptr && spaceLocations != nullptr) {
            const uint32_t count = locateInfo->spaceCount < spaceLocations->locationCount
                                       ? locateInfo->spaceCount
                                       : spaceLocations->locationCount;
            std::vector<uint32_t> gazeSlots;
            {
                std::lock_guard<std::mutex> guard(State().mutex);
                for (uint32_t i = 0; i < count && i < spaceLocations->locationCount; ++i) {
                    const auto it = rec->spaces.find(locateInfo->spaces[i]);
                    if (it != rec->spaces.end() && it->second.isGaze) {
                        gazeSlots.push_back(i);
                    }
                }
            }
            /* fill outside the table lock */
            for (uint32_t i : gazeSlots) {
                FillGazeLocationData(&spaceLocations->locations[i], locateInfo->time,
                                     locateInfo->baseSpace, rec, session);
            }
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrCreateActionSpace(XrSession session,
                                        const XrActionSpaceCreateInfo* createInfo,
                                        XrSpace* space)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec || !rec->createActionSpace) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (createInfo == nullptr || space == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        const bool isGazeAction = rec->gazeActions.count(createInfo->action) != 0;
        const XrResult res = rec->createActionSpace(session, createInfo, space);
        LogF("xrCreateActionSpace: action=%p inGazeSet=%d -> res=%d",
             (void*)(uintptr_t)createInfo->action, isGazeAction ? 1 : 0, (int)res);

        if (XR_FAILED(res) && isGazeAction) {
            /* Some runtimes refuse a space for an action they never saw bound
             * (we keep the eye gaze profile away from them). Hand out a token
             * that only this layer resolves so the app still gets a gaze space. */
            auto* token = new SyntheticSpace{kSyntheticSpaceMagic};
            {
                std::lock_guard<std::mutex> guard(State().mutex);
                SpaceRec spaceRec;
                spaceRec.session = session;
                spaceRec.action = createInfo->action;
                spaceRec.isGaze = true;
                spaceRec.synthetic = true;
                rec->spaces[(XrSpace)(uintptr_t)token] = spaceRec;
            }
            *space = (XrSpace)(uintptr_t)token;
            LogF("xrCreateActionSpace: runtime refused (%d) -> synthetic gaze space %p handed out",
                 (int)res, (void*)(uintptr_t)*space);
            return XR_SUCCESS;
        }

        if (XR_SUCCEEDED(res)) {
            std::lock_guard<std::mutex> guard(State().mutex);
            SpaceRec spaceRec;
            spaceRec.session = session;
            spaceRec.action = createInfo->action;
            spaceRec.isGaze = rec->gazeActions.count(createInfo->action) != 0;
            rec->spaces[*space] = spaceRec;
            if (spaceRec.isGaze) {
                LogF("xrCreateActionSpace: gaze action space %p registered",
                     (void*)(uintptr_t)*space);
            }
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrCreateReferenceSpace(XrSession session,
                                           const XrReferenceSpaceCreateInfo* createInfo,
                                           XrSpace* space)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindBySession(session);
        if (!rec || !rec->createReferenceSpace) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (createInfo == nullptr || space == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        const XrResult res = rec->createReferenceSpace(session, createInfo, space);
        if (XR_SUCCEEDED(res)) {
            std::lock_guard<std::mutex> guard(State().mutex);
            SpaceRec spaceRec;
            spaceRec.session = session;
            spaceRec.action = XR_NULL_HANDLE;
            spaceRec.isGaze = false;
            rec->spaces[*space] = spaceRec;
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrDestroySpace(XrSpace space)
{
    try {
        LogInit();
        std::shared_ptr<InstanceRec> rec;
        bool synthetic = false;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (const auto& entry : State().instances) {
                const auto it = entry.second->spaces.find(space);
                if (it != entry.second->spaces.end()) {
                    synthetic = it->second.synthetic;
                    entry.second->spaces.erase(it);
                    rec = entry.second;
                    break;
                }
            }
        }
        if (synthetic) {
            /* Our own token: never hand it to the runtime. */
            delete reinterpret_cast<SyntheticSpace*>((uintptr_t)space);
            LogF("xrDestroySpace: synthetic gaze space %p released", (void*)(uintptr_t)space);
            return XR_SUCCESS;
        }
        if (!rec) {
            rec = FindFirst();
        }
        if (!rec || !rec->destroySpace) {
            return XR_ERROR_HANDLE_INVALID;
        }
        return rec->destroySpace(space);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrCreateActionSet(XrInstance instance,
                                      const XrActionSetCreateInfo* createInfo,
                                      XrActionSet* actionSet)
{
    try {
        LogInit();
        const std::shared_ptr<InstanceRec> rec = FindByInstance(instance);
        if (!rec || !rec->createActionSet) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrResult res = rec->createActionSet(rec->nextInstance, createInfo, actionSet);
        if (XR_SUCCEEDED(res) && actionSet != nullptr) {
            std::lock_guard<std::mutex> guard(State().mutex);
            rec->actionSets.insert(*actionSet);
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrDestroyActionSet(XrActionSet actionSet)
{
    try {
        LogInit();
        std::shared_ptr<InstanceRec> rec;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (const auto& entry : State().instances) {
                if (entry.second->actionSets.erase(actionSet) != 0) {
                    rec = entry.second;
                    break;
                }
            }
            if (rec) {
                /* Destroying an action set implicitly destroys its actions. */
                for (auto it = rec->actionToSet.begin(); it != rec->actionToSet.end();) {
                    if (it->second == actionSet) {
                        rec->gazeActions.erase(it->first);
                        it = rec->actionToSet.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
        }
        if (!rec) {
            rec = FindFirst();
        }
        if (!rec || !rec->destroyActionSet) {
            return XR_ERROR_HANDLE_INVALID;
        }
        return rec->destroyActionSet(actionSet);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrCreateAction(XrActionSet actionSet,
                                   const XrActionCreateInfo* createInfo, XrAction* action)
{
    try {
        LogInit();
        std::shared_ptr<InstanceRec> rec = FindByPredicate(
            [&actionSet](const InstanceRec& r) { return r.actionSets.count(actionSet) != 0; });
        if (!rec) {
            rec = FindFirst();
        }
        if (!rec || !rec->createAction) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrResult res = rec->createAction(actionSet, createInfo, action);
        if (createInfo != nullptr) {
            LogF("xrCreateAction: name=\"%s\" type=%d subactionPaths=%u -> res=%d",
                 createInfo->actionName, (int)createInfo->actionType,
                 createInfo->countSubactionPaths, (int)res);
        }
        if (XR_SUCCEEDED(res) && action != nullptr) {
            std::lock_guard<std::mutex> guard(State().mutex);
            rec->actionToSet[*action] = actionSet;
        }
        return res;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

XrResult XRAPI_PTR fxrDestroyAction(XrAction action)
{
    try {
        LogInit();
        std::shared_ptr<InstanceRec> rec;
        {
            std::lock_guard<std::mutex> guard(State().mutex);
            for (const auto& entry : State().instances) {
                if (entry.second->actionToSet.erase(action) != 0) {
                    rec = entry.second;
                    rec->gazeActions.erase(action);
                    break;
                }
            }
        }
        if (!rec) {
            rec = FindFirst();
        }
        if (!rec || !rec->destroyAction) {
            return XR_ERROR_HANDLE_INVALID;
        }
        return rec->destroyAction(action);
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}

} // namespace

/* -------------------------------------------------------------- negotiate */

} // namespace osc2gaze

extern "C" XRAPI_ATTR XrResult XRAPI_PTR xrNegotiateLoaderApiLayerInterface(
    const XrNegotiateLoaderInfo* loaderInfo, const char* layerName,
    XrNegotiateApiLayerRequest* apiLayerRequest)
{
    using namespace osc2gaze;
    try {
        LogInit();
        if (loaderInfo == nullptr || apiLayerRequest == nullptr) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
            loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION ||
            loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo)) {
            LogF("negotiate: bad loader info struct (type=%d version=%u size=%zu)",
                 (int)loaderInfo->structType, (unsigned)loaderInfo->structVersion,
                 loaderInfo->structSize);
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
            loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION) {
            LogF("negotiate: loader interface version [%u..%u] not supported (need %u)",
                 (unsigned)loaderInfo->minInterfaceVersion,
                 (unsigned)loaderInfo->maxInterfaceVersion,
                 (unsigned)XR_CURRENT_LOADER_API_LAYER_VERSION);
            return XR_ERROR_VALIDATION_FAILURE;
        }

        apiLayerRequest->structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
        apiLayerRequest->structVersion = XR_API_LAYER_INFO_STRUCT_VERSION;
        apiLayerRequest->structSize = sizeof(XrNegotiateApiLayerRequest);
        apiLayerRequest->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;

        XrVersion apiVersion = XR_MAKE_VERSION(
            XR_VERSION_MAJOR(XR_CURRENT_API_VERSION), XR_VERSION_MINOR(XR_CURRENT_API_VERSION),
            XR_VERSION_PATCH(XR_CURRENT_API_VERSION));
        if (loaderInfo->maxApiVersion < apiVersion) {
            apiVersion = loaderInfo->maxApiVersion;
        }
        apiLayerRequest->layerApiVersion = apiVersion;
        apiLayerRequest->getInstanceProcAddr = &osc2gaze::Layer_GetInstanceProcAddr;
        apiLayerRequest->createApiLayerInstance = &osc2gaze::Layer_CreateApiLayerInstance;

        LogF("negotiate ok: layer \"%s\" (registered name: \"%s\")", kLayerName,
             layerName != nullptr ? layerName : "(null)");
        return XR_SUCCESS;
    }
    catch (...) {
        return XR_ERROR_RUNTIME_FAILURE;
    }
}
