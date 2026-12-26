using Microsoft.UI.Dispatching;
using Microsoft.UI.Input;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using System.Runtime.InteropServices;
using WinRT;

namespace LocalRDP.WinUI;

public sealed partial class MainWindow : Window
{
    private nint _viewer = nint.Zero;
    private nint _host = nint.Zero;
    private bool _panelAttached;
    private bool _connected;
    private bool _hostRunning;
    private bool _localCursor = true;
    private float _sharpness = 0.45f;
    private bool _isFullscreen;
    private bool _fsBarPinned;
    private bool _fsBarHovered;
    private long _fsBarLastHoverTick;
    private readonly DispatcherQueueTimer _statsTimer;

    [DllImport("user32.dll")]
    private static extern uint MapVirtualKeyW(uint uCode, uint uMapType);

    public MainWindow()
    {
        InitializeComponent();
        _viewer = NativeBase.lrdp_viewer_create();
        _host = NativeBase.lrdp_host_create();

        Closed += (_, _) =>
        {
            _statsTimer?.Stop();
            if (_viewer != nint.Zero) { NativeBase.lrdp_viewer_destroy(_viewer); _viewer = nint.Zero; }
            if (_host != nint.Zero) { NativeBase.lrdp_host_destroy(_host); _host = nint.Zero; }
        };

        _statsTimer = DispatcherQueue.CreateTimer();
        _statsTimer.Interval = TimeSpan.FromMilliseconds(500);
        _statsTimer.Tick += OnStatsTick;
        _statsTimer.Start();
    }

    private void EnsurePanelAttached()
    {
        if (_panelAttached || _viewer == nint.Zero) return;
        float sx = Math.Max(0.1f, VideoPanel.CompositionScaleX);
        float sy = Math.Max(0.1f, VideoPanel.CompositionScaleY);
        uint w = (uint)Math.Max(640, Math.Round(VideoPanel.ActualWidth * sx));
        uint h = (uint)Math.Max(480, Math.Round(VideoPanel.ActualHeight * sy));
        nint panelUnk = MarshalInspectable<SwapChainPanel>.FromManaged(VideoPanel);
        if (panelUnk != nint.Zero)
        {
            _panelAttached = NativeBase.lrdp_viewer_attach_swapchain_panel(_viewer, panelUnk, w, h, sx, sy) != 0;
            Marshal.Release(panelUnk);
            if (_panelAttached)
            {
                NativeBase.lrdp_viewer_set_sharpness(_viewer, _sharpness);
            }
        }
    }

    private void OnVideoPanelSizeChanged(object sender, SizeChangedEventArgs e)
    {
        if (!_panelAttached)
        {
            EnsurePanelAttached();
            return;
        }
        float sx = Math.Max(0.1f, VideoPanel.CompositionScaleX);
        float sy = Math.Max(0.1f, VideoPanel.CompositionScaleY);
        uint w = (uint)Math.Max(64, Math.Round(e.NewSize.Width * sx));
        uint h = (uint)Math.Max(64, Math.Round(e.NewSize.Height * sy));
        NativeBase.lrdp_viewer_resize_viewport(_viewer, w, h);
        NativeBase.lrdp_viewer_set_composition_scale(_viewer, sx, sy);
    }

    private void OnVideoPanelScaleChanged(SwapChainPanel sender, object args)
    {
        if (!_panelAttached || _viewer == nint.Zero) return;
        float sx = Math.Max(0.1f, sender.CompositionScaleX);
        float sy = Math.Max(0.1f, sender.CompositionScaleY);
        uint w = (uint)Math.Max(64, Math.Round(sender.ActualWidth * sx));
        uint h = (uint)Math.Max(64, Math.Round(sender.ActualHeight * sy));
        NativeBase.lrdp_viewer_resize_viewport(_viewer, w, h);
        NativeBase.lrdp_viewer_set_composition_scale(_viewer, sx, sy);
    }

    private void RequestResizeToPanel()
    {
        if (!_connected || _viewer == nint.Zero) return;
        uint w = (uint)Math.Max(640, (int)Math.Round(VideoPanel.ActualWidth * VideoPanel.CompositionScaleX)) & ~1u;
        uint h = (uint)Math.Max(480, (int)Math.Round(VideoPanel.ActualHeight * VideoPanel.CompositionScaleY)) & ~1u;
        uint scale = SelectedTag(ScaleBox, 150);
        NativeBase.lrdp_viewer_request_resize(_viewer, w, h, scale, 160);
    }

    private void OnScaleSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        RequestResizeToPanel();
    }

    private uint SelectedTag(ComboBox box, uint fallback)
    {
        if (box.SelectedItem is ComboBoxItem item && uint.TryParse(item.Tag?.ToString(), out uint v))
            return v;
        return fallback;
    }

    private void OnConnectClick(object sender, RoutedEventArgs e)
    {
        if (_viewer == nint.Zero) return;
        if (_connected)
        {
            NativeBase.lrdp_viewer_disconnect(_viewer);
            _connected = false;
            ConnectBtn.Content = "Connect";
            return;
        }

        EnsurePanelAttached();
        string host = HostBox.Text.Trim();
        ushort port = ushort.TryParse(PortBox.Text.Trim(), out ushort p) ? p : (ushort)3399;
        uint codec = SelectedTag(CodecBox, 3);
        uint scale = SelectedTag(ScaleBox, 150);
        uint w = (uint)Math.Max(1280, (int)(VideoPanel.ActualWidth * VideoPanel.CompositionScaleX)) & ~1u;
        uint h = (uint)Math.Max(720, (int)(VideoPanel.ActualHeight * VideoPanel.CompositionScaleY)) & ~1u;

        if (NativeBase.lrdp_viewer_connect(_viewer, host, port, w, h, 160, 200_000_000, codec, scale, 1, _localCursor ? 1 : 0) != 0)
        {
            _connected = true;
            ConnectBtn.Content = "Disconnect";
            VideoPanel.Focus(FocusState.Programmatic);
        }
        else
        {
            ViewerStatusText.Text = $"Viewer: Failed to connect to {host}:{port}";
        }
    }

    private void OnToggleCursorClick(object sender, RoutedEventArgs e)
    {
        _localCursor = !_localCursor;
        string lbl = _localCursor ? "Cursor: 0ms" : "Cursor: Mac";
        CursorBtn.Content = lbl;
        FsCursorBtn.Content = lbl;
        if (_connected && _viewer != nint.Zero)
        {
            NativeBase.lrdp_viewer_set_cursor_mode(_viewer, _localCursor ? 0 : 1);
        }
    }

    private void OnCycleSharpnessClick(object sender, RoutedEventArgs e)
    {
        _sharpness = _sharpness < 0.1f ? 0.45f : (_sharpness < 0.6f ? 0.80f : 0.0f);
        SharpBtn.Content = $"CAS: {_sharpness:0.00}";
        FsSharpBtn.Content = $"CAS {_sharpness:0.00}";
        if (_viewer != nint.Zero) NativeBase.lrdp_viewer_set_sharpness(_viewer, _sharpness);
    }

    private void OnToggleFullscreenClick(object sender, RoutedEventArgs e)
    {
        _isFullscreen = !_isFullscreen;
        if (_isFullscreen)
        {
            WindowedTopBar.Visibility = Visibility.Collapsed;
            WindowedStatusBar.Visibility = Visibility.Collapsed;
            AppWindow.SetPresenter(AppWindowPresenterKind.FullScreen);
            FullscreenTopBar.Visibility = Visibility.Visible;
            _fsBarLastHoverTick = Environment.TickCount64;
            DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, () => RequestResizeToPanel());
        }
        else
        {
            FullscreenTopBar.Visibility = Visibility.Collapsed;
            AppWindow.SetPresenter(AppWindowPresenterKind.Default);
            WindowedTopBar.Visibility = Visibility.Visible;
            WindowedStatusBar.Visibility = Visibility.Visible;
        }
    }

    private void OnFsPinClick(object sender, RoutedEventArgs e)
    {
        _fsBarPinned = FsPinBtn.IsChecked == true;
        FsPinBtn.Content = _fsBarPinned ? "PIN" : "pin";
    }

    private void OnFsCycleHiDpiClick(object sender, RoutedEventArgs e)
    {
        ScaleBox.SelectedIndex = (ScaleBox.SelectedIndex + 1) % ScaleBox.Items.Count;
        FsHiDpiBtn.Content = $"HiDPI {SelectedTag(ScaleBox, 150)}%";
    }

    private void OnSendF11Click(object sender, RoutedEventArgs e)
    {
        if (!_connected || _viewer == nint.Zero) return;
        NativeBase.lrdp_viewer_send_key(_viewer, 0x57, 0x7A, 1);
        NativeBase.lrdp_viewer_send_key(_viewer, 0x57, 0x7A, 0);
    }

    private void OnMinimizeClick(object sender, RoutedEventArgs e)
    {
        if (AppWindow.Presenter is OverlappedPresenter op) op.Minimize();
        else
        {
            OnToggleFullscreenClick(sender, e);
            if (AppWindow.Presenter is OverlappedPresenter op2) op2.Minimize();
        }
    }

    private void OnCloseClick(object sender, RoutedEventArgs e) => Close();

    private void OnFloatingBarPointerEntered(object sender, PointerRoutedEventArgs e)
    {
        _fsBarHovered = true;
        _fsBarLastHoverTick = Environment.TickCount64;
    }

    private void OnFloatingBarPointerExited(object sender, PointerRoutedEventArgs e)
    {
        _fsBarHovered = false;
        _fsBarLastHoverTick = Environment.TickCount64;
    }

    private void OnToggleHostClick(object sender, RoutedEventArgs e)
    {
        if (_host == nint.Zero) return;
        if (!_hostRunning)
        {
            ushort port = ushort.TryParse(PortBox.Text.Trim(), out ushort p) ? p : (ushort)3399;
            if (NativeBase.lrdp_host_start(_host, port, 0, 60, 120_000_000, 2, 1) != 0)
            {
                _hostRunning = true;
                HostToggleBtn.IsChecked = true;
                HostToggleBtn.Content = $"Sharing PC (:{port})";
            }
            else
            {
                HostToggleBtn.IsChecked = false;
                HostStatusText.Text = "WinHost: Failed to start";
            }
        }
        else
        {
            NativeBase.lrdp_host_stop(_host);
            _hostRunning = false;
            HostToggleBtn.IsChecked = false;
            HostToggleBtn.Content = "Share This PC (:3399)";
        }
    }

    private (float nx, float ny) ToNorm(PointerRoutedEventArgs e)
    {
        var pt = e.GetCurrentPoint(VideoPanel).Position;
        float nx = (float)Math.Clamp(pt.X / Math.Max(1.0, VideoPanel.ActualWidth), 0.0, 1.0);
        float ny = (float)Math.Clamp(pt.Y / Math.Max(1.0, VideoPanel.ActualHeight), 0.0, 1.0);
        return (nx, ny);
    }

    private void OnVideoPointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (_isFullscreen)
        {
            var pt = e.GetCurrentPoint(VideoPanel).Position;
            if (pt.Y <= 10.0)
            {
                _fsBarLastHoverTick = Environment.TickCount64;
                if (FullscreenTopBar.Visibility != Visibility.Visible)
                    FullscreenTopBar.Visibility = Visibility.Visible;
            }
            else if (FullscreenTopBar.Visibility == Visibility.Visible && !_fsBarPinned && !_fsBarHovered && pt.Y > 56.0)
            {
                if (Environment.TickCount64 - _fsBarLastHoverTick > 500)
                    FullscreenTopBar.Visibility = Visibility.Collapsed;
            }
        }
        if (!_connected || _viewer == nint.Zero) return;
        var (nx, ny) = ToNorm(e);
        NativeBase.lrdp_viewer_send_mouse_move(_viewer, nx, ny);
    }

    private void OnVideoPointerPressed(object sender, PointerRoutedEventArgs e)
    {
        VideoPanel.Focus(FocusState.Pointer);
        if (!_connected || _viewer == nint.Zero) return;
        var (nx, ny) = ToNorm(e);
        var props = e.GetCurrentPoint(VideoPanel).Properties;
        byte btn = props.IsRightButtonPressed ? (byte)1 : (props.IsMiddleButtonPressed ? (byte)2 : (byte)0);
        NativeBase.lrdp_viewer_send_mouse_button(_viewer, nx, ny, btn, 1);
    }

    private void OnVideoPointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (!_connected || _viewer == nint.Zero) return;
        var (nx, ny) = ToNorm(e);
        var kind = e.GetCurrentPoint(VideoPanel).Properties.PointerUpdateKind;
        byte btn = kind == PointerUpdateKind.RightButtonReleased ? (byte)1
                 : (kind == PointerUpdateKind.MiddleButtonReleased ? (byte)2 : (byte)0);
        NativeBase.lrdp_viewer_send_mouse_button(_viewer, nx, ny, btn, 0);
    }

    private void OnVideoPointerWheelChanged(object sender, PointerRoutedEventArgs e)
    {
        if (!_connected || _viewer == nint.Zero) return;
        var (nx, ny) = ToNorm(e);
        var props = e.GetCurrentPoint(VideoPanel).Properties;
        int delta = props.MouseWheelDelta;
        if (props.IsHorizontalMouseWheel)
            NativeBase.lrdp_viewer_send_mouse_wheel(_viewer, nx, ny, delta, 0);
        else
            NativeBase.lrdp_viewer_send_mouse_wheel(_viewer, nx, ny, 0, delta);
    }

    private void OnVideoKeyDown(object sender, KeyRoutedEventArgs e)
    {
        bool ctrl = InputKeyboardSource.GetKeyStateForCurrentThread(Windows.System.VirtualKey.Control).HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down);
        bool alt = InputKeyboardSource.GetKeyStateForCurrentThread(Windows.System.VirtualKey.Menu).HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down);

        if (e.Key == Windows.System.VirtualKey.F11 || (ctrl && alt && e.Key == Windows.System.VirtualKey.F))
        {
            OnToggleFullscreenClick(sender, e);
            e.Handled = true;
            return;
        }
        if (ctrl && alt && e.Key == Windows.System.VirtualKey.R)
        {
            RequestResizeToPanel();
            e.Handled = true;
            return;
        }
        if (ctrl && alt && e.Key == Windows.System.VirtualKey.H)
        {
            ScaleBox.SelectedIndex = (ScaleBox.SelectedIndex + 1) % ScaleBox.Items.Count;
            e.Handled = true;
            return;
        }
        if (ctrl && alt && e.Key == Windows.System.VirtualKey.C)
        {
            OnToggleCursorClick(sender, e);
            e.Handled = true;
            return;
        }
        if (ctrl && alt && e.Key == Windows.System.VirtualKey.S)
        {
            OnCycleSharpnessClick(sender, e);
            e.Handled = true;
            return;
        }
        if (!_connected || _viewer == nint.Zero) return;
        ushort vk = (ushort)e.Key;
        ushort scan = (ushort)MapVirtualKeyW(vk, 0);
        uint flags = 1u | (e.KeyStatus.IsExtendedKey ? 2u : 0u);
        NativeBase.lrdp_viewer_send_key(_viewer, scan, vk, flags);
    }

    private void OnVideoKeyUp(object sender, KeyRoutedEventArgs e)
    {
        if (!_connected || _viewer == nint.Zero) return;
        ushort vk = (ushort)e.Key;
        ushort scan = (ushort)MapVirtualKeyW(vk, 0);
        uint flags = e.KeyStatus.IsExtendedKey ? 2u : 0u;
        NativeBase.lrdp_viewer_send_key(_viewer, scan, vk, flags);
    }

    private void OnVideoCharacterReceived(UIElement sender, CharacterReceivedRoutedEventArgs args)
    {
        if (!_connected || _viewer == nint.Zero) return;
        ushort ch = args.Character;
        if (ch >= 0x80)
        {
            NativeBase.lrdp_viewer_send_unicode(_viewer, ch, 1);
            NativeBase.lrdp_viewer_send_unicode(_viewer, ch, 0);
        }
    }

    private void OnStatsTick(DispatcherQueueTimer sender, object args)
    {
        if (_viewer != nint.Zero && NativeBase.lrdp_viewer_get_stats(_viewer, out var vst) != 0)
        {
            if (vst.Connected != 0)
            {
                string c = vst.Codec == 3 ? "HEVC10" : (vst.Codec == 2 ? "HEVC" : "H264");
                ViewerStatusText.Text = $"Viewer: {vst.StreamWidth}x{vst.StreamHeight}@{vst.ActiveFps}Hz ({c}) | {vst.MeasuredFps:0.0} fps | RTT {vst.RttMs:0.00}ms | Enc {vst.EncodeMs:0.0}ms | Dec {vst.DecodeMs:0.00}ms | {vst.BitrateMbps:0.0} Mbps";
                FsStatusText.Text = $"{HostBox.Text.Trim()} | {vst.StreamWidth}x{vst.StreamHeight} {c} | {vst.MeasuredFps:0} fps | {vst.RttMs:0.1}ms";
                FsHiDpiBtn.Content = $"HiDPI {SelectedTag(ScaleBox, 150)}%";
            }
            else if (_connected)
            {
                _connected = false;
                ConnectBtn.Content = "Connect";
                ViewerStatusText.Text = "Viewer: Disconnected";
            }
        }
        if (_isFullscreen && FullscreenTopBar.Visibility == Visibility.Visible && !_fsBarPinned && !_fsBarHovered)
        {
            if (Environment.TickCount64 - _fsBarLastHoverTick > 2800)
                FullscreenTopBar.Visibility = Visibility.Collapsed;
        }
        if (_host != nint.Zero && NativeBase.lrdp_host_get_stats(_host, out var hst) != 0 && hst.Running != 0)
        {
            HostStatusText.Text = hst.HasClient != 0
                ? $"WinHost: Streaming {hst.CaptureWidth}x{hst.CaptureHeight} | {hst.MeasuredFps:0.0} fps | {hst.BitrateMbps:0.0} Mbps | Enc {hst.EncodeMs:0.0}ms"
                : $"WinHost: Listening ({hst.CaptureWidth}x{hst.CaptureHeight}, waiting for Mac Viewer)";
        }
        else
        {
            HostStatusText.Text = "WinHost: Stopped";
        }
    }
}
