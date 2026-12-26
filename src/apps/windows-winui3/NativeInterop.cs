using System.Runtime.InteropServices;

namespace LocalRDP.WinUI;

[StructLayout(LayoutKind.Sequential)]
internal struct LrdpViewerStats
{
    public uint StructSize;
    public uint Connected;
    public uint StreamWidth;
    public uint StreamHeight;
    public uint ActiveFps;
    public uint Codec;
    public uint HwAccelerated;
    public double MeasuredFps;
    public double BitrateMbps;
    public double RttMs;
    public double EncodeMs;
    public double DecodeMs;
    public ulong TotalDecodedFrames;
}

[StructLayout(LayoutKind.Sequential)]
internal struct LrdpHostStats
{
    public uint StructSize;
    public uint Running;
    public uint HasClient;
    public uint CaptureWidth;
    public uint CaptureHeight;
    public uint ActiveCodec;
    public double MeasuredFps;
    public double BitrateMbps;
    public double EncodeMs;
    public ulong TotalEncodedFrames;
}

internal static partial class NativeBase
{
    private const string DllName = "local_rdp_base.dll";

    // ==================== Viewer C ABI ====================
    [LibraryImport(DllName)]
    internal static partial nint lrdp_viewer_create();

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_destroy(nint handle);

    [LibraryImport(DllName)]
    internal static partial int lrdp_viewer_attach_swapchain_panel(nint handle, nint swapChainPanelIUnknown, uint width, uint height, float scaleX, float scaleY);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_set_composition_scale(nint handle, float scaleX, float scaleY);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_resize_viewport(nint handle, uint width, uint height);

    [LibraryImport(DllName, StringMarshalling = StringMarshalling.Utf8)]
    internal static partial int lrdp_viewer_connect(
        nint handle, string host, ushort port,
        uint width, uint height, uint fps, uint bitrateBps,
        uint codec, uint scalePct, int enableAudio, int localCursor);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_disconnect(nint handle);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_send_mouse_move(nint handle, float normX, float normY);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_send_mouse_button(nint handle, float normX, float normY, byte button, int down);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_send_mouse_wheel(nint handle, float normX, float normY, int dx, int dy);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_send_key(nint handle, ushort scanCode, ushort vkCode, uint flags);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_send_unicode(nint handle, ushort utf16Unit, int down);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_set_cursor_mode(nint handle, int showServerCursor);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_request_resize(nint handle, uint width, uint height, uint scalePct, uint fps);

    [LibraryImport(DllName)]
    internal static partial void lrdp_viewer_set_sharpness(nint handle, float amount);

    [LibraryImport(DllName)]
    internal static partial int lrdp_viewer_get_stats(nint handle, out LrdpViewerStats stats);

    // ==================== Host C ABI (Mac -> Windows) ====================
    [LibraryImport(DllName)]
    internal static partial nint lrdp_host_create();

    [LibraryImport(DllName)]
    internal static partial void lrdp_host_destroy(nint handle);

    [LibraryImport(DllName)]
    internal static partial int lrdp_host_start(
        nint handle, ushort port, uint outputIndex, uint fps,
        uint bitrateBps, uint preferredCodec, int enableAudio);

    [LibraryImport(DllName)]
    internal static partial void lrdp_host_stop(nint handle);

    [LibraryImport(DllName)]
    internal static partial int lrdp_host_get_stats(nint handle, out LrdpHostStats stats);
}
