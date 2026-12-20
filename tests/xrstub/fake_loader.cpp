/* ============================================================================
 *  fake_loader - 绕过系统里的其它 API 层，直接把「我们的 layer + 假运行时」
 *  按 loader 的协议拼起来，跑一遍眼追动作的完整流程。
 *
 *  这样能回答一个关键问题：layer 自己的 createActionSpace / locateSpace 逻辑
 *  到底对不对（排除 VectorXR / StreamMirror / Virtual Desktop 这些层的干扰）。
 *
 *    fake_loader.exe [..\..\openxr_layer\bin\OSC2GazeLayer.dll]
 * ==========================================================================*/
#include <windows.h>

#define XR_USE_PLATFORM_WIN32 1

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include <cstdio>
#include <cstring>

namespace {

HMODULE g_stub = nullptr;
PFN_xrGetInstanceProcAddr g_stubGipa = nullptr;
PFN_xrGetInstanceProcAddr g_activeGipa = nullptr; /* 实例建好后切到 layer 的 GIPA */
PFN_xrCreateInstance g_stubCreateInstance = nullptr;

XrResult XRAPI_CALL NextCreateApiLayerInstance(const XrInstanceCreateInfo* info,
                                               const XrApiLayerCreateInfo* layerInfo,
                                               XrInstance* instance)
{
    /* 链尾契约检查（真实 loader 下的下一层也会做类似校验）：
       fake 链里入口条目的 next == nullptr，说明本层就是最后一层，
       调用方必须把 layerInfo->nextInfo 前进一格（变成 nullptr）再调用。
       若还指着入口条目，说明上一层没推进 nextInfo —— 真机上下一层要么
       递归调自己、要么返回 XR_ERROR_INITIALIZATION_FAILED(-6)（实测过）。 */
    const bool contract_ok = (layerInfo == nullptr) || (layerInfo->nextInfo == nullptr);
    printf("  [fake-loader] -> stub runtime xrCreateInstance (%u ext) nextInfo=%s\n",
           info ? info->enabledExtensionCount : 0,
           contract_ok ? "nullptr(ok)" : "UNEXPECTED(未推进)");
    if (!contract_ok) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    return g_stubCreateInstance(info, instance);
}

template <typename T>
bool GetFn(XrInstance instance, const char* name, T* out)
{
    PFN_xrVoidFunction fn = nullptr;
    if (XR_FAILED(g_activeGipa(instance, name, &fn)) || !fn) {
        printf("  [fake-loader] 取不到 %s\n", name);
        return false;
    }
    *out = reinterpret_cast<T>(fn);
    return true;
}

#define SHOW(call)                                                                       \
    do {                                                                                 \
        const XrResult _r = (call);                                                      \
        printf("  %-50s -> %d\n", #call, (int)_r);                                       \
    } while (0)

} // namespace

int main(int argc, char** argv)
{
    const char* layerPath = argc > 1 ? argv[1]
                                     : "..\\..\\openxr_layer\\bin\\OSC2GazeLayer.dll";
    const char* stubPath = argc > 2 ? argv[2] : "xrstub.dll";

    HMODULE stub = LoadLibraryA(stubPath);
    if (!stub) {
        printf("载入 %s 失败 (err=%lu)\n", stubPath, GetLastError());
        return 2;
    }
    g_stub = stub;
    g_stubGipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(
        GetProcAddress(stub, "xrGetInstanceProcAddr"));
    if (!g_stubGipa) {
        printf("stub 没有 xrGetInstanceProcAddr（stub 只需导出 negotiate，GIPA 由它自己给）\n");
    }
    /* stub 只导出 negotiate；GIPA 需要通过协商拿到 —— 这里直接调用它的导出。 */
    auto negotiate = reinterpret_cast<PFN_xrNegotiateLoaderRuntimeInterface>(
        GetProcAddress(stub, "xrNegotiateLoaderRuntimeInterface"));
    if (!negotiate) {
        printf("stub 没有导出 xrNegotiateLoaderRuntimeInterface\n");
        return 2;
    }
    XrNegotiateLoaderInfo loaderInfo{};
    loaderInfo.structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
    loaderInfo.structVersion = XR_LOADER_INFO_STRUCT_VERSION;
    loaderInfo.structSize = sizeof(loaderInfo);
    loaderInfo.minInterfaceVersion = 1;
    loaderInfo.maxInterfaceVersion = 1;
    loaderInfo.minApiVersion = XR_MAKE_VERSION(1, 0, 26);
    loaderInfo.maxApiVersion = XR_MAKE_VERSION(1, 0, 26);

    XrNegotiateRuntimeRequest runtimeRequest{};
    if (XR_FAILED(negotiate(&loaderInfo, &runtimeRequest))) {
        printf("stub 协商失败\n");
        return 2;
    }
    g_stubGipa = runtimeRequest.getInstanceProcAddr;
    PFN_xrVoidFunction fn = nullptr;
    g_stubGipa(XR_NULL_HANDLE, "xrCreateInstance", &fn);
    g_stubCreateInstance = reinterpret_cast<PFN_xrCreateInstance>(fn);
    printf("stub 运行时就绪 (%p / %p)\n", (void*)g_stubGipa, (void*)g_stubCreateInstance);

    /* ---- 载入并协商我们的 layer ---- */
    HMODULE layerDll = LoadLibraryA(layerPath);
    if (!layerDll) {
        printf("载入 layer 失败：%s (err=%lu)\n", layerPath, GetLastError());
        return 2;
    }
    auto layerNegotiate = reinterpret_cast<PFN_xrNegotiateLoaderApiLayerInterface>(
        GetProcAddress(layerDll, "xrNegotiateLoaderApiLayerInterface"));
    if (!layerNegotiate) {
        printf("layer 没有导出 xrNegotiateLoaderApiLayerInterface\n");
        return 2;
    }

    XrNegotiateApiLayerRequest layerRequest{};
    if (XR_FAILED(layerNegotiate(&loaderInfo, "XR_APILAYER_OSC2Gaze", &layerRequest))) {
        printf("layer 协商失败\n");
        return 2;
    }
    printf("layer 协商成功：iface v%u api 0x%llx\n", layerRequest.layerInterfaceVersion,
           (unsigned long long)layerRequest.layerApiVersion);

    /* ---- 组 XrApiLayerCreateInfo，把 stub 当作下一层 ---- */
    XrApiLayerNextInfo nextInfo{};
    nextInfo.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO;
    nextInfo.structVersion = XR_API_LAYER_NEXT_INFO_STRUCT_VERSION;
    nextInfo.structSize = sizeof(nextInfo);
    strcpy_s(nextInfo.layerName, "OSC2GazeStubNext");
    nextInfo.nextGetInstanceProcAddr = g_stubGipa;
    nextInfo.nextCreateApiLayerInstance = &NextCreateApiLayerInstance;
    nextInfo.next = nullptr;

    XrApiLayerCreateInfo layerCreateInfo{};
    layerCreateInfo.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO;
    layerCreateInfo.structVersion = XR_API_LAYER_CREATE_INFO_STRUCT_VERSION;
    layerCreateInfo.structSize = sizeof(layerCreateInfo);
    layerCreateInfo.loaderInstance = nullptr;
    strcpy_s(layerCreateInfo.settings_file_location, "fake_loader_settings.json");
    layerCreateInfo.nextInfo = &nextInfo;

    const char* exts[] = {XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,
                          XR_HTC_FACIAL_TRACKING_EXTENSION_NAME};
    XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(createInfo.applicationInfo.applicationName, "FakeLoaderProbe");
    createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 26);
    createInfo.enabledExtensionCount = 2;
    createInfo.enabledExtensionNames = exts;

    printf("\n[创建实例（layer 会把眼追扩展过滤掉再往下传）]\n");
    XrInstance instance = XR_NULL_HANDLE;
    SHOW(layerRequest.createApiLayerInstance(&createInfo, &layerCreateInfo, &instance));
    if (instance == XR_NULL_HANDLE) return 3;

    /* 之后的调用必须走 layer 的 GIPA，否则等于绕过被测对象。 */
    g_activeGipa = layerRequest.getInstanceProcAddr;

    /* ---- 后面的调用全部走 layer 的 GIPA（和真实应用一样） ---- */
    PFN_xrSuggestInteractionProfileBindings suggestBindings = nullptr;
    PFN_xrCreateSession createSession = nullptr;
    PFN_xrCreateActionSet createActionSet = nullptr;
    PFN_xrCreateAction createAction = nullptr;
    PFN_xrCreateActionSpace createActionSpace = nullptr;
    PFN_xrLocateSpace locateSpace = nullptr;
    PFN_xrGetActionStatePose getActionStatePose = nullptr;
    PFN_xrStringToPath stringToPath = nullptr;
    PFN_xrAttachSessionActionSets attachSets = nullptr;
    PFN_xrGetCurrentInteractionProfile getCurrentProfile = nullptr;

    GetFn(instance, "xrSuggestInteractionProfileBindings", &suggestBindings);
    GetFn(instance, "xrCreateSession", &createSession);
    GetFn(instance, "xrCreateActionSet", &createActionSet);
    GetFn(instance, "xrCreateAction", &createAction);
    GetFn(instance, "xrCreateActionSpace", &createActionSpace);
    GetFn(instance, "xrLocateSpace", &locateSpace);
    GetFn(instance, "xrGetActionStatePose", &getActionStatePose);
    GetFn(instance, "xrStringToPath", &stringToPath);
    GetFn(instance, "xrAttachSessionActionSets", &attachSets);
    GetFn(instance, "xrGetCurrentInteractionProfile", &getCurrentProfile);

    printf("\n[会话 + 动作]\n");
    XrSession session = XR_NULL_HANDLE;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.systemId = 1;
    SHOW(createSession(instance, &sci, &session));

    XrPath gazePosePath = XR_NULL_PATH;
    XrPath profilePath = XR_NULL_PATH;
    SHOW(stringToPath(instance, "/user/eyes_ext/input/gaze_ext/pose", &gazePosePath));
    SHOW(stringToPath(instance, "/interaction_profiles/ext/eye_gaze_interaction", &profilePath));

    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy_s(asci.actionSetName, "probe");
    strcpy_s(asci.localizedActionSetName, "Probe");
    XrActionSet actionSet = XR_NULL_HANDLE;
    SHOW(createActionSet(instance, &asci, &actionSet));

    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    strcpy_s(aci.actionName, "gaze_action");
    strcpy_s(aci.localizedActionName, "Gaze");
    aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
    XrAction gazeAction = XR_NULL_HANDLE;
    SHOW(createAction(actionSet, &aci, &gazeAction));

    XrActionSuggestedBinding sb{gazeAction, gazePosePath};
    XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    suggested.interactionProfile = profilePath;
    suggested.countSuggestedBindings = 1;
    suggested.suggestedBindings = &sb;
    SHOW(suggestBindings(instance, &suggested));

    if (attachSets) {
        XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        ai.countActionSets = 1;
        ai.actionSets = &actionSet;
        SHOW(attachSets(session, &ai));
    }

    XrActionSpaceCreateInfo spaceCi{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    spaceCi.action = gazeAction;
    spaceCi.poseInActionSpace.orientation.w = 1.0f;
    XrSpace gazeSpace = XR_NULL_HANDLE;
    SHOW(createActionSpace(session, &spaceCi, &gazeSpace));

    XrReferenceSpaceCreateInfo refCi{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    refCi.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    refCi.poseInReferenceSpace.orientation.w = 1.0f;
    PFN_xrCreateReferenceSpace createRefSpace = nullptr;
    GetFn(instance, "xrCreateReferenceSpace", &createRefSpace);
    XrSpace localSpace = XR_NULL_HANDLE;
    if (createRefSpace) SHOW(createRefSpace(session, &refCi, &localSpace));

    if (getCurrentProfile) {
        XrPath userEyes = XR_NULL_PATH;
        stringToPath(instance, "/user/eyes_ext", &userEyes);
        XrInteractionProfileState st{XR_TYPE_INTERACTION_PROFILE_STATE};
        SHOW(getCurrentProfile(session, userEyes, &st));
        printf("     profile = %llu (eye gaze profile = %llu)\n",
               (unsigned long long)st.interactionProfile, (unsigned long long)profilePath);
    }

    /* ---- XR_HTC_facial_tracking：layer 自己实现，权重来自面部共享内存 ---- */
    printf("\n[面部追踪]\n");
    PFN_xrCreateFacialTrackerHTC createFacial = nullptr;
    PFN_xrDestroyFacialTrackerHTC destroyFacial = nullptr;
    PFN_xrGetFacialExpressionsHTC getFacial = nullptr;
    GetFn(instance, "xrCreateFacialTrackerHTC", &createFacial);
    GetFn(instance, "xrDestroyFacialTrackerHTC", &destroyFacial);
    GetFn(instance, "xrGetFacialExpressionsHTC", &getFacial);
    printf("  入口可用：create=%d destroy=%d get=%d\n", createFacial != nullptr,
           destroyFacial != nullptr, getFacial != nullptr);

    PFN_xrGetSystemProperties getSystemProperties = nullptr;
    GetFn(instance, "xrGetSystemProperties", &getSystemProperties);
    if (getSystemProperties) {
        XrSystemFacialTrackingPropertiesHTC fp{XR_TYPE_SYSTEM_FACIAL_TRACKING_PROPERTIES_HTC};
        XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
        sp.next = &fp;
        const XrResult pr = getSystemProperties(instance, 1, &sp);
        printf("  systemProps=%d eye=%d lip=%d\n", (int)pr, (int)fp.supportEyeFacialTracking,
               (int)fp.supportLipFacialTracking);
    }

    if (createFacial && destroyFacial && getFacial) {
        for (int type = 1; type <= 2; ++type) {
            const uint32_t count = (type == 1) ? XR_FACIAL_EXPRESSION_EYE_COUNT_HTC
                                               : XR_FACIAL_EXPRESSION_LIP_COUNT_HTC;
            XrFacialTrackerCreateInfoHTC fci{XR_TYPE_FACIAL_TRACKER_CREATE_INFO_HTC};
            fci.facialTrackingType = (XrFacialTrackingTypeHTC)type;
            XrFacialTrackerHTC tracker = XR_NULL_HANDLE;
            const XrResult cr = createFacial(session, &fci, &tracker);

            float weights[XR_FACIAL_EXPRESSION_LIP_COUNT_HTC] = {};
            XrFacialExpressionsHTC fe{XR_TYPE_FACIAL_EXPRESSIONS_HTC};
            fe.expressionCount = count;
            fe.expressionWeightings = weights;
            const XrResult gr = getFacial(tracker, &fe);

            XrFacialExpressionsHTC tooSmall{XR_TYPE_FACIAL_EXPRESSIONS_HTC};
            tooSmall.expressionCount = count - 1;
            tooSmall.expressionWeightings = weights;
            const XrResult sr = getFacial(tracker, &tooSmall);

            printf("  %s: create=%d get=%d active=%d small=%d w0=%.3f w1=%.3f w3=%.3f w13=%.3f\n",
                   (type == 1) ? "eye" : "lip", (int)cr, (int)gr, (int)fe.isActive, (int)sr,
                   weights[0], weights[1], weights[3], weights[13]);
            destroyFacial(tracker);
            const XrResult after = getFacial(tracker, &fe);
            printf("  %s: afterDestroy=%d (expect %d)\n", (type == 1) ? "eye" : "lip",
                   (int)after, (int)XR_ERROR_HANDLE_INVALID);
        }
    }

    printf("\n[逐帧]\n");
    for (int i = 0; i < 3; ++i) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = gazeAction;
        XrActionStatePose ps{XR_TYPE_ACTION_STATE_POSE};
        getActionStatePose(session, &gi, &ps);

        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        XrEyeGazeSampleTimeEXT sample{XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT};
        loc.next = &sample;
        const XrResult lr = locateSpace(gazeSpace, localSpace, 1000000000ll * (i + 1), &loc);
        printf("  frame %d: isActive=%d flags=0x%llx (res=%d) q=(%.3f,%.3f,%.3f,%.3f)\n", i,
               ps.isActive, (unsigned long long)loc.locationFlags, (int)lr, loc.pose.orientation.x,
               loc.pose.orientation.y, loc.pose.orientation.z, loc.pose.orientation.w);
        Sleep(50);
    }

    printf("\n完成\n");
    return 0;
}
