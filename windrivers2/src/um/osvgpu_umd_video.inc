/* SPDX-License-Identifier: MIT */
/* Decoding is unsupported. Video processing uses synchronized CPU staging.
 * All entry points retain their WDK prototypes, including on 32-bit Windows. */
static void osvgpu_video_error(D3D10DDI_HDEVICE h, HRESULT status)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    if (device && device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

/* Unsupported operations retain their exact argument types. A void DDI reports
 * an invalid accelerator handle through the runtime error callback. */
#define VIDEO_INVALID(name, ...) \
    static VOID APIENTRY video_##name(D3D10DDI_HDEVICE h, __VA_ARGS__) \
    { osvgpu_video_error(h, E_INVALIDARG); }
#define VIDEO_REFUSE(name, status, ...) \
    static HRESULT APIENTRY video_##name(D3D10DDI_HDEVICE, __VA_ARGS__) { return status; }
#define VIDEO_SIZE(name, ...) \
    static SIZE_T APIENTRY video_##name(D3D10DDI_HDEVICE, __VA_ARGS__) { return 0; }
#define VIDEO_DESTROY(name, type) \
    static VOID APIENTRY video_##name(D3D10DDI_HDEVICE, type) {}

static VOID APIENTRY video_GetVideoDecoderProfileCount(
    D3D10DDI_HDEVICE, UINT* out)
{
    if (out) memset(out, 0, sizeof(*out));
}

VIDEO_INVALID(GetVideoDecoderProfile, UINT, GUID*)
static VOID APIENTRY video_CheckVideoDecoderFormat(
    D3D10DDI_HDEVICE, CONST GUID*, DXGI_FORMAT, BOOL* out)
{
    if (out) memset(out, 0, sizeof(*out));
}

static VOID APIENTRY video_GetVideoDecoderConfigCount(
    D3D10DDI_HDEVICE, CONST D3D11_1DDI_VIDEO_DECODER_DESC*, UINT* out)
{
    if (out) memset(out, 0, sizeof(*out));
}

VIDEO_INVALID(GetVideoDecoderConfig, CONST D3D11_1DDI_VIDEO_DECODER_DESC*, UINT, D3D11_1DDI_VIDEO_DECODER_CONFIG*)
static VOID APIENTRY video_GetVideoDecoderBufferTypeCount(
    D3D10DDI_HDEVICE, CONST D3D11_1DDI_VIDEO_DECODER_DESC*, UINT * out)
{
    if (out) memset(out, 0, sizeof(*out));
}

VIDEO_INVALID(GetVideoDecoderBufferInfo, CONST D3D11_1DDI_VIDEO_DECODER_DESC*, UINT, D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO*)
VIDEO_SIZE(CalcPrivateVideoDecoderSize, CONST D3D11_1DDIARG_CREATEVIDEODECODER*)
VIDEO_REFUSE(CreateVideoDecoder, E_INVALIDARG, CONST D3D11_1DDIARG_CREATEVIDEODECODER*, D3D11_1DDI_HDECODE, D3D11_1DDI_HRTDECODE)
VIDEO_DESTROY(DestroyVideoDecoder, D3D11_1DDI_HDECODE)
VIDEO_REFUSE(VideoDecoderExtension, E_INVALIDARG, D3D11_1DDI_HDECODE, CONST D3D11_1DDIARG_VIDEODECODEREXTENSION*)
VIDEO_REFUSE(VideoDecoderBeginFrame, E_INVALIDARG, D3D11_1DDI_HDECODE, CONST D3D11_1DDIARG_VIDEODECODERBEGINFRAME*)
VIDEO_INVALID(VideoDecoderEndFrame, D3D11_1DDI_HDECODE)
VIDEO_REFUSE(VideoDecoderSubmitBuffers, E_INVALIDARG, D3D11_1DDI_HDECODE, UINT, CONST D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC*)
#include "osvgpu_umd_vidproc.inc"
VIDEO_DESTROY(DestroyVideoProcessorEnum, D3D11_1DDI_HVIDEOPROCESSORENUM)
VIDEO_INVALID(GetVideoProcessorCustomRate, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT, UINT, D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE*)
VIDEO_INVALID(GetVideoProcessorFilterRange, D3D11_1DDI_HVIDEOPROCESSORENUM, D3D11_1DDI_VIDEO_PROCESSOR_FILTER,
    D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE*)
VIDEO_DESTROY(DestroyVideoProcessor, D3D11_1DDI_HVIDEOPROCESSOR)
static VOID APIENTRY video_VideoProcessorSetOutputAlphaFillMode(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE mode,UINT)
{
    if (mode != D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetOutputConstriction(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,BOOL enabled,SIZE)
{
    if (enabled) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetOutputStereoMode(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,BOOL enabled)
{
    if (enabled) osvgpu_video_error(h,E_INVALIDARG);
}
VIDEO_REFUSE(VideoProcessorSetOutputExtension, E_FAIL, D3D11_1DDI_HVIDEOPROCESSOR, CONST GUID*, UINT, void*)
VIDEO_REFUSE(VideoProcessorGetOutputExtension, E_FAIL, D3D11_1DDI_HVIDEOPROCESSOR, CONST GUID*, UINT, void*)
static VOID APIENTRY video_VideoProcessorSetStreamFrameFormat(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,D3D11_1DDI_VIDEO_FRAME_FORMAT f)
{
    if (i || f != D3D11_1DDI_VIDEO_FRAME_FORMAT_PROGRESSIVE) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamOutputRate(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE rate,BOOL,const DXGI_RATIONAL *)
{
    if (i || rate != D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamAlpha(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,BOOL enabled,FLOAT alpha)
{
    if (i || (enabled && alpha != 1)) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamPalette(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,UINT entries,const UINT *)
{
    if (i || entries) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamPixelAspectRatio(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,BOOL enabled,const DXGI_RATIONAL *src,const DXGI_RATIONAL *dst)
{
    if (i || (enabled && (!src || !dst || src->Numerator != src->Denominator || dst->Numerator != dst->Denominator))) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamLumaKey(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,BOOL enabled,FLOAT,FLOAT)
{
    if (i || enabled) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamStereoFormat(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,BOOL enabled,D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT,BOOL,BOOL,D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE,int)
{
    if (i || enabled) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamAutoProcessingMode(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,BOOL)
{
    if (i) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_VideoProcessorSetStreamFilter(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,D3D11_1DDI_VIDEO_PROCESSOR_FILTER,BOOL enabled,int)
{
    if (i || enabled) osvgpu_video_error(h,E_INVALIDARG);
}
VIDEO_REFUSE(VideoProcessorSetStreamExtension, E_FAIL, D3D11_1DDI_HVIDEOPROCESSOR, UINT, CONST GUID*, UINT, void*)
VIDEO_REFUSE(VideoProcessorGetStreamExtension, E_FAIL, D3D11_1DDI_HVIDEOPROCESSOR, UINT, CONST GUID*, UINT, void*)
VIDEO_SIZE(CalcPrivateVideoDecoderOutputViewSize, CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW*)
VIDEO_REFUSE(CreateVideoDecoderOutputView, E_INVALIDARG, CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW*, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW,
    D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW)
VIDEO_DESTROY(DestroyVideoDecoderOutputView, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW)
VIDEO_DESTROY(DestroyVideoProcessorInputView, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW)
VIDEO_DESTROY(DestroyVideoProcessorOutputView, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW)
/* Blt submits pending writes and takes a synchronized read lock. */
static VOID APIENTRY video_VideoProcessorInputViewReadAfterWriteHazard(D3D10DDI_HDEVICE,
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW,D3D10DDI_HRESOURCE) {}
static HRESULT APIENTRY video_GetContentProtectionCaps(
    D3D10DDI_HDEVICE, CONST GUID* crypto, CONST GUID*, D3D11_1DDI_VIDEO_CONTENT_PROTECTION_CAPS* caps)
{
    static const GUID none = {0};
    if (!caps) return E_INVALIDARG;
    memset(caps, 0, sizeof(*caps));
    return crypto && memcmp(crypto, &none, sizeof(none)) ? D3DDDIERR_UNSUPPORTEDCRYPTO : S_OK;
}

VIDEO_REFUSE(GetCryptoKeyExchangeType, D3DDDIERR_UNSUPPORTEDCRYPTO, CONST GUID*, CONST GUID*, UINT, GUID*)
VIDEO_SIZE(CalcPrivateCryptoSessionSize, CONST D3D11_1DDIARG_CREATECRYPTOSESSION*)
VIDEO_REFUSE(CreateCryptoSession, D3DDDIERR_UNSUPPORTEDCRYPTO, CONST D3D11_1DDIARG_CREATECRYPTOSESSION*, D3D11_1DDI_HCRYPTOSESSION,
    D3D11_1DDI_HRTCRYPTOSESSION)
VIDEO_DESTROY(DestroyCryptoSession, D3D11_1DDI_HCRYPTOSESSION)
static VOID APIENTRY video_GetCertificateSize(
    D3D10DDI_HDEVICE, CONST D3D11_1DDI_CERTIFICATE_INFO*, UINT* out)
{
    if (out) memset(out, 0, sizeof(*out));
}

VIDEO_INVALID(GetCertificate, CONST D3D11_1DDI_CERTIFICATE_INFO*, UINT, BYTE*)
VIDEO_REFUSE(NegotiateCryptoSessionKeyExchange, E_INVALIDARG, D3D11_1DDI_HCRYPTOSESSION, UINT, BYTE*)
VIDEO_INVALID(EncryptionBlt, D3D11_1DDI_HCRYPTOSESSION, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE, UINT, CONST VOID*)
VIDEO_INVALID(DecryptionBlt, D3D11_1DDI_HCRYPTOSESSION, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE, CONST
    D3D11_1DDI_ENCRYPTED_BLOCK_INFO*, UINT, CONST VOID*, UINT, CONST VOID*)
VIDEO_INVALID(StartSessionKeyRefresh, D3D11_1DDI_HCRYPTOSESSION, UINT, VOID*)
VIDEO_INVALID(FinishSessionKeyRefresh, D3D11_1DDI_HCRYPTOSESSION)
VIDEO_INVALID(GetEncryptionBltKey, D3D11_1DDI_HCRYPTOSESSION, UINT, VOID*)
VIDEO_SIZE(CalcPrivateAuthenticatedChannelSize, CONST D3D11_1DDIARG_CREATEAUTHENTICATEDCHANNEL*)
VIDEO_REFUSE(CreateAuthenticatedChannel, E_INVALIDARG, D3D11_1DDIARG_CREATEAUTHENTICATEDCHANNEL*, D3D11_1DDI_HAUTHCHANNEL,
    D3D11_1DDI_HRTAUTHCHANNEL)
VIDEO_DESTROY(DestroyAuthenticatedChannel, D3D11_1DDI_HAUTHCHANNEL)
VIDEO_REFUSE(NegotiateAuthenticatedChannelKeyExchange, E_INVALIDARG, D3D11_1DDI_HAUTHCHANNEL, UINT, VOID*)
VIDEO_REFUSE(QueryAuthenticatedChannel, E_INVALIDARG, D3D11_1DDI_HAUTHCHANNEL, UINT, CONST VOID*, UINT, VOID*)
VIDEO_REFUSE(ConfigureAuthenticatedChannel, E_INVALIDARG, D3D11_1DDI_HAUTHCHANNEL, UINT, CONST VOID*, D3D11_1DDI_AUTHENTICATED_CONFIGURE_OUTPUT*)
VIDEO_REFUSE(VideoDecoderGetHandle, E_INVALIDARG, D3D11_1DDI_HDECODE, HANDLE*)
VIDEO_REFUSE(CryptoSessionGetHandle, E_INVALIDARG, D3D11_1DDI_HCRYPTOSESSION, HANDLE*)
static VOID APIENTRY video_VideoProcessorSetStreamRotation(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSOR,UINT i,BOOL enabled,D3D11_1DDI_VIDEO_PROCESSOR_ROTATION r)
{
    if (i || (enabled && r != D3D11_1DDI_VIDEO_PROCESSOR_ROTATION_IDENTITY)) osvgpu_video_error(h,E_INVALIDARG);
}
static VOID APIENTRY video_GetCaptureHandle(
    D3D10DDI_HDEVICE h, D3D11_1DDI_GETCAPTUREHANDLEDATA* out)
{
    if (out) out->hAllocation = out->DataOffset = out->DataSize = 0;
    osvgpu_video_error(h, DXGI_ERROR_UNSUPPORTED);
}


#undef VIDEO_INVALID
#undef VIDEO_REFUSE
#undef VIDEO_SIZE
#undef VIDEO_DESTROY

static const D3D11_1DDI_VIDEODEVICEFUNCS osvgpu_video_table = {
    .pfnGetVideoDecoderProfileCount = video_GetVideoDecoderProfileCount,
    .pfnGetVideoDecoderProfile = video_GetVideoDecoderProfile,
    .pfnCheckVideoDecoderFormat = video_CheckVideoDecoderFormat,
    .pfnGetVideoDecoderConfigCount = video_GetVideoDecoderConfigCount,
    .pfnGetVideoDecoderConfig = video_GetVideoDecoderConfig,
    .pfnGetVideoDecoderBufferTypeCount = video_GetVideoDecoderBufferTypeCount,
    .pfnGetVideoDecoderBufferInfo = video_GetVideoDecoderBufferInfo,
    .pfnCalcPrivateVideoDecoderSize = video_CalcPrivateVideoDecoderSize,
    .pfnCreateVideoDecoder = video_CreateVideoDecoder,
    .pfnDestroyVideoDecoder = video_DestroyVideoDecoder,
    .pfnVideoDecoderExtension = video_VideoDecoderExtension,
    .pfnVideoDecoderBeginFrame = video_VideoDecoderBeginFrame,
    .pfnVideoDecoderEndFrame = video_VideoDecoderEndFrame,
    .pfnVideoDecoderSubmitBuffers = video_VideoDecoderSubmitBuffers,
    .pfnCalcPrivateVideoProcessorEnumSize = video_CalcPrivateVideoProcessorEnumSize,
    .pfnCreateVideoProcessorEnum = video_CreateVideoProcessorEnum,
    .pfnDestroyVideoProcessorEnum = video_DestroyVideoProcessorEnum,
    .pfnCheckVideoProcessorFormat = video_CheckVideoProcessorFormat,
    .pfnGetVideoProcessorCaps = video_GetVideoProcessorCaps,
    .pfnGetVideoProcessorRateConversionCaps = video_GetVideoProcessorRateConversionCaps,
    .pfnGetVideoProcessorCustomRate = video_GetVideoProcessorCustomRate,
    .pfnGetVideoProcessorFilterRange = video_GetVideoProcessorFilterRange,
    .pfnCalcPrivateVideoProcessorSize = video_CalcPrivateVideoProcessorSize,
    .pfnCreateVideoProcessor = video_CreateVideoProcessor,
    .pfnDestroyVideoProcessor = video_DestroyVideoProcessor,
    .pfnVideoProcessorSetOutputTargetRect = video_VideoProcessorSetOutputTargetRect,
    .pfnVideoProcessorSetOutputBackgroundColor = video_VideoProcessorSetOutputBackgroundColor,
    .pfnVideoProcessorSetOutputColorSpace = video_VideoProcessorSetOutputColorSpace,
    .pfnVideoProcessorSetOutputAlphaFillMode = video_VideoProcessorSetOutputAlphaFillMode,
    .pfnVideoProcessorSetOutputConstriction = video_VideoProcessorSetOutputConstriction,
    .pfnVideoProcessorSetOutputStereoMode = video_VideoProcessorSetOutputStereoMode,
    .pfnVideoProcessorSetOutputExtension = video_VideoProcessorSetOutputExtension,
    .pfnVideoProcessorGetOutputExtension = video_VideoProcessorGetOutputExtension,
    .pfnVideoProcessorSetStreamFrameFormat = video_VideoProcessorSetStreamFrameFormat,
    .pfnVideoProcessorSetStreamColorSpace = video_VideoProcessorSetStreamColorSpace,
    .pfnVideoProcessorSetStreamOutputRate = video_VideoProcessorSetStreamOutputRate,
    .pfnVideoProcessorSetStreamSourceRect = video_VideoProcessorSetStreamSourceRect,
    .pfnVideoProcessorSetStreamDestRect = video_VideoProcessorSetStreamDestRect,
    .pfnVideoProcessorSetStreamAlpha = video_VideoProcessorSetStreamAlpha,
    .pfnVideoProcessorSetStreamPalette = video_VideoProcessorSetStreamPalette,
    .pfnVideoProcessorSetStreamPixelAspectRatio = video_VideoProcessorSetStreamPixelAspectRatio,
    .pfnVideoProcessorSetStreamLumaKey = video_VideoProcessorSetStreamLumaKey,
    .pfnVideoProcessorSetStreamStereoFormat = video_VideoProcessorSetStreamStereoFormat,
    .pfnVideoProcessorSetStreamAutoProcessingMode = video_VideoProcessorSetStreamAutoProcessingMode,
    .pfnVideoProcessorSetStreamFilter = video_VideoProcessorSetStreamFilter,
    .pfnVideoProcessorSetStreamExtension = video_VideoProcessorSetStreamExtension,
    .pfnVideoProcessorGetStreamExtension = video_VideoProcessorGetStreamExtension,
    .pfnVideoProcessorBlt = video_VideoProcessorBlt,
    .pfnCalcPrivateVideoDecoderOutputViewSize = video_CalcPrivateVideoDecoderOutputViewSize,
    .pfnCreateVideoDecoderOutputView = video_CreateVideoDecoderOutputView,
    .pfnDestroyVideoDecoderOutputView = video_DestroyVideoDecoderOutputView,
    .pfnCalcPrivateVideoProcessorInputViewSize = video_CalcPrivateVideoProcessorInputViewSize,
    .pfnCreateVideoProcessorInputView = video_CreateVideoProcessorInputView,
    .pfnDestroyVideoProcessorInputView = video_DestroyVideoProcessorInputView,
    .pfnCalcPrivateVideoProcessorOutputViewSize = video_CalcPrivateVideoProcessorOutputViewSize,
    .pfnCreateVideoProcessorOutputView = video_CreateVideoProcessorOutputView,
    .pfnDestroyVideoProcessorOutputView = video_DestroyVideoProcessorOutputView,
    .pfnVideoProcessorInputViewReadAfterWriteHazard = video_VideoProcessorInputViewReadAfterWriteHazard,
    .pfnGetContentProtectionCaps = video_GetContentProtectionCaps,
    .pfnGetCryptoKeyExchangeType = video_GetCryptoKeyExchangeType,
    .pfnCalcPrivateCryptoSessionSize = video_CalcPrivateCryptoSessionSize,
    .pfnCreateCryptoSession = video_CreateCryptoSession,
    .pfnDestroyCryptoSession = video_DestroyCryptoSession,
    .pfnGetCertificateSize = video_GetCertificateSize,
    .pfnGetCertificate = video_GetCertificate,
    .pfnNegotiateCryptoSessionKeyExchange = video_NegotiateCryptoSessionKeyExchange,
    .pfnEncryptionBlt = video_EncryptionBlt,
    .pfnDecryptionBlt = video_DecryptionBlt,
    .pfnStartSessionKeyRefresh = video_StartSessionKeyRefresh,
    .pfnFinishSessionKeyRefresh = video_FinishSessionKeyRefresh,
    .pfnGetEncryptionBltKey = video_GetEncryptionBltKey,
    .pfnCalcPrivateAuthenticatedChannelSize = video_CalcPrivateAuthenticatedChannelSize,
    .pfnCreateAuthenticatedChannel = video_CreateAuthenticatedChannel,
    .pfnDestroyAuthenticatedChannel = video_DestroyAuthenticatedChannel,
    .pfnNegotiateAuthenticatedChannelKeyExchange = video_NegotiateAuthenticatedChannelKeyExchange,
    .pfnQueryAuthenticatedChannel = video_QueryAuthenticatedChannel,
    .pfnConfigureAuthenticatedChannel = video_ConfigureAuthenticatedChannel,
    .pfnVideoDecoderGetHandle = video_VideoDecoderGetHandle,
    .pfnCryptoSessionGetHandle = video_CryptoSessionGetHandle,
    .pfnVideoProcessorSetStreamRotation = video_VideoProcessorSetStreamRotation,
    .pfnGetCaptureHandle = video_GetCaptureHandle,
};

#include "osvgpu/video_retrieval.h"

/* Process-local receipts for the device probe, including non-trace builds. */
static volatile LONG osvgpu_video_retrieval_forms;
__declspec(dllexport) UINT WINAPI OsvgpuTakeVideoRetrievalForms(void)
{
    return (UINT)InterlockedExchange(&osvgpu_video_retrieval_forms, 0);
}

static HRESULT APIENTRY osvgpu_subobject(D3D10DDI_HDEVICE h, UINT32 id, SIZE_T bytes,
    void *args, SIZE_T output_bytes, void *out)
{
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("RetrieveSubObject id", (HRESULT)id);
    osvgpu_trace_status("RetrieveSubObject input bytes", (HRESULT)bytes);
    osvgpu_trace_status("RetrieveSubObject output bytes", (HRESULT)output_bytes);
#endif
    if (id != D3D11_1DDI_VIDEO_FUNCTIONS) return E_NOINTERFACE;
    if (!osvgpu_device_from_handle(h) || !args || bytes != sizeof(D3D11_1DDI_VIDEO_INPUT)) {
        InterlockedOr(&osvgpu_video_retrieval_forms, OSVGPU_VIDEO_TABLE_REJECTED);
        return E_INVALIDARG;
    }
    const D3D11_1DDI_VIDEO_INPUT *input = args;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("RetrieveSubObject table in input", input->p11VideoDeviceFuncs != NULL);
    osvgpu_trace_status("RetrieveSubObject relocate", input->Relocate);
#endif
    if (out && output_bytes >= sizeof(osvgpu_video_table)) {
        memcpy(out, &osvgpu_video_table, sizeof(osvgpu_video_table));
        InterlockedOr(&osvgpu_video_retrieval_forms, OSVGPU_VIDEO_TABLE_OUTPUT);
    } else {
        /* The input may carry the table destination. Leave the runtime's
         * reserved output byte alone when this form is used. */
        if (!input->p11VideoDeviceFuncs ||
            (output_bytes && (!out || output_bytes != sizeof(UINT8)))) {
            InterlockedOr(&osvgpu_video_retrieval_forms, OSVGPU_VIDEO_TABLE_REJECTED);
            return E_INVALIDARG;
        }
        *input->p11VideoDeviceFuncs = osvgpu_video_table;
        InterlockedOr(&osvgpu_video_retrieval_forms, output_bytes ?
            OSVGPU_VIDEO_TABLE_INPUT_RESERVED : OSVGPU_VIDEO_TABLE_INPUT);
    }
    return S_OK;
}
