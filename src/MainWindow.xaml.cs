using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using NAudio.CoreAudioApi;
using SignalPirate.Services;

namespace SignalPirate;

public partial class MainWindow : Window
{
    private readonly AudioDeviceService _audio = new();
    private SpotifyDiscordGuardService? _guard;
    private Point _dragStart;
    private bool _isDragging;
    private bool _isAdjustingDeviceVolume;

    public MainWindow()
    {
        InitializeComponent();
    }

    private void Window_Loaded(object sender, RoutedEventArgs e)
    {
        _guard = new SpotifyDiscordGuardService();
        _guard.StatusChanged += status => Dispatcher.BeginInvoke(() => GuardStatusText.Text = status);
        _guard.HintChanged += hint => Dispatcher.BeginInvoke(() =>
        {
            if (string.IsNullOrWhiteSpace(hint))
            {
                GuardHintBorder.Visibility = Visibility.Collapsed;
                GuardHintText.Text = string.Empty;
            }
            else
            {
                GuardHintText.Text = hint;
                GuardHintBorder.Visibility = Visibility.Visible;
            }
        });
        _guard.TopologyChanged += () => Dispatcher.BeginInvoke(RefreshBay);

        GuardLogPathText.Text = $"Log: {_guard.LogFilePath}";
        _guard.IsAutoResumeEnabled = AutoResumeCheckBox.IsChecked == true;
        _guard.IsGuardEnabled = GuardEnabledCheckBox.IsChecked == true;
        GuardStatusText.Text = _guard.CurrentStatus;

        RefreshBay();
    }

    private void Window_Closed(object? sender, EventArgs e)
    {
        _guard?.Dispose();
        _guard = null;
    }

    /// <summary>Re-read the machine's real state and show exactly that. Never show intended state as fact.</summary>
    public void RefreshBay()
    {
        if (_isDragging || _isAdjustingDeviceVolume) return;

        PlaybackDevicesList.ItemsSource = _audio.GetDevices(DataFlow.Render);
        RecordingDevicesList.ItemsSource = _audio.GetDevices(DataFlow.Capture);

        var renderSessions = _audio.GetProgramSessions(DataFlow.Render);
        var captureSessions = _audio.GetProgramSessions(DataFlow.Capture);
        ProgramsList.ItemsSource = renderSessions.Concat(captureSessions).ToList();
    }

    private void Refresh_Click(object sender, RoutedEventArgs e)
    {
        RefreshBay();
        BayActionStatusText.Text = $"Refreshed at {DateTime.Now:HH:mm:ss}";
    }

    private void SetPlaybackDefault_Click(object sender, RoutedEventArgs e)
    {
        if (PlaybackDevicesList.SelectedItem is not AudioDeviceView device)
        {
            BayActionStatusText.Text = "Select a playback device first.";
            return;
        }

        try
        {
            RoutingService.SetDefaultDevice(device);
            RefreshBay();
            var verifiedDefault = _audio.GetDevices(DataFlow.Render).FirstOrDefault(d => d.IsDefault);
            BayActionStatusText.Text = $"Default playback verified: {verifiedDefault?.Name ?? "(none)"}";
        }
        catch (Exception ex)
        {
            BayActionStatusText.Text = $"Default switch failed: {ex.Message}";
        }
    }

    private void SetRecordingDefault_Click(object sender, RoutedEventArgs e)
    {
        if (RecordingDevicesList.SelectedItem is not AudioDeviceView device)
        {
            BayActionStatusText.Text = "Select a recording device first.";
            return;
        }

        try
        {
            RoutingService.SetDefaultDevice(device);
            RefreshBay();
            var verifiedDefault = _audio.GetDevices(DataFlow.Capture).FirstOrDefault(d => d.IsDefault);
            BayActionStatusText.Text = $"Default recording verified: {verifiedDefault?.Name ?? "(none)"}";
        }
        catch (Exception ex)
        {
            BayActionStatusText.Text = $"Default switch failed: {ex.Message}";
        }
    }

    private void ProgramsList_PreviewMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        _dragStart = e.GetPosition(null);
    }

    private void ProgramsList_PreviewMouseMove(object sender, MouseEventArgs e)
    {
        if (e.LeftButton != MouseButtonState.Pressed) return;

        var pos = e.GetPosition(null);
        var diff = _dragStart - pos;
        if (Math.Abs(diff.X) < SystemParameters.MinimumHorizontalDragDistance &&
            Math.Abs(diff.Y) < SystemParameters.MinimumVerticalDragDistance)
        {
            return;
        }

        if (ProgramsList.SelectedItem is not ProgramSessionView session) return;

        _isDragging = true;
        try
        {
            DragDrop.DoDragDrop(ProgramsList, session, DragDropEffects.Move);
        }
        finally
        {
            _isDragging = false;
        }
    }

    private void DeviceList_DragOver(object sender, DragEventArgs e)
    {
        e.Effects = e.Data.GetDataPresent(typeof(ProgramSessionView))
            ? DragDropEffects.Move
            : DragDropEffects.None;
        e.Handled = true;
    }

    private void DeviceList_Drop(object sender, DragEventArgs e)
    {
        if (sender is not ListBox list) return;
        if (!e.Data.GetDataPresent(typeof(ProgramSessionView))) return;

        var session = (ProgramSessionView)e.Data.GetData(typeof(ProgramSessionView))!;

        // Hit-test the exact ListBoxItem under the drop cursor so the user doesn't have to pre-select it.
        AudioDeviceView? targetDevice = null;
        if (e.OriginalSource is DependencyObject depObj &&
            ItemsControl.ContainerFromElement(list, depObj) is ListBoxItem item &&
            item.DataContext is AudioDeviceView hitDevice)
        {
            targetDevice = hitDevice;
        }
        else if (list.SelectedItem is AudioDeviceView selectedDevice)
        {
            targetDevice = selectedDevice;
        }

        if (targetDevice == null) return;

        bool applied = RoutingService.RouteProgramToDevice(session, targetDevice);
        Thread.Sleep(60);

        // Verify against real Core Audio state rather than assuming intended state stuck.
        RefreshBay();
        var verified = _audio.GetProgramSessions(targetDevice.Flow)
            .FirstOrDefault(s => s.ProcessId == session.ProcessId);

        if (verified != null)
        {
            BayActionStatusText.Text =
                $"Routed {session.ProcessName} (Applied={applied}) — verified on: {verified.CurrentDeviceName}";
        }
        else
        {
            BayActionStatusText.Text =
                $"Policy set for {session.ProcessName} -> {targetDevice.Name} (Applied={applied}; session inactive/moved on next stream)";
        }
    }

    private void GuardEnabledCheckBox_Changed(object sender, RoutedEventArgs e)
    {
        if (_guard == null) return;
        _guard.IsGuardEnabled = GuardEnabledCheckBox.IsChecked == true;
    }

    private void AutoResumeCheckBox_Changed(object sender, RoutedEventArgs e)
    {
        if (_guard == null) return;
        _guard.IsAutoResumeEnabled = AutoResumeCheckBox.IsChecked == true;
    }

    private void DeviceVolumeSlider_PreviewMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        _isAdjustingDeviceVolume = true;
    }

    private void DeviceVolumeSlider_PreviewMouseLeftButtonUp(object sender, MouseButtonEventArgs e)
    {
        _isAdjustingDeviceVolume = false;
        RefreshBay();
    }

    private void DeviceVolumeSlider_ValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (sender is not Slider slider) return;
        if (!_isAdjustingDeviceVolume && !slider.IsMouseCaptureWithin && !slider.IsKeyboardFocusWithin)
            return;
        if (slider.DataContext is not AudioDeviceView device) return;

        try
        {
            _audio.SetDeviceVolume(device.Id, e.NewValue);
            BayActionStatusText.Text = $"Device volume \"{device.Name}\": {(int)Math.Round(e.NewValue)}%";

            // Update sibling % TextBlock live while scrubbing without resetting ItemsSource mid-drag
            if (slider.Parent is Grid rowGrid && rowGrid.Children.Count >= 4 &&
                rowGrid.Children[3] is TextBlock pctLabel)
            {
                pctLabel.Text = device.IsMuted ? "MUTED" : $"{(int)Math.Round(e.NewValue)}%";
            }
        }
        catch (Exception ex)
        {
            BayActionStatusText.Text = $"Volume change failed: {ex.Message}";
        }
    }

    private void DeviceMute_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not CheckBox cb || cb.DataContext is not AudioDeviceView device) return;

        try
        {
            bool targetMute = cb.IsChecked == true;
            _audio.SetDeviceMute(device.Id, targetMute);
            RefreshBay();
            BayActionStatusText.Text = $"{(targetMute ? "Muted" : "Unmuted")} \"{device.Name}\"";
        }
        catch (Exception ex)
        {
            BayActionStatusText.Text = $"Mute toggle failed: {ex.Message}";
        }
    }
}
