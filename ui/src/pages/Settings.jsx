import React, { useState, useEffect } from 'react';
import {
  Box, Typography, Paper, Switch, FormControlLabel,
  Button, Alert, Snackbar, CircularProgress,
  Chip, IconButton, Tooltip, TextField,
  RadioGroup, Radio, FormControl,
} from '@mui/material';
import {
  Download, DeleteOutline, CheckCircle, Error as ErrorIcon,
  Warning, Refresh, Usb, Memory,
} from '@mui/icons-material';
import { useSettings } from '../context/SettingsContext';
import SliderRow from '../components/SliderRow';
import HotkeyRow from '../components/HotkeyRow';

const DRIVER_STATUS = {
  installed:       { color: 'success', label: 'Installed & Active',          Icon: CheckCircle },
  not_installed:   { color: 'error',   label: 'Not Installed',               Icon: ErrorIcon   },
  reboot_required: { color: 'warning', label: 'Driver Installed (Not Active)', Icon: Warning     },
};

function ToggleRow({ label, hint, checked, onChange, disabled = false }) {
  return (
    <FormControlLabel
      disabled={disabled}
      control={<Switch checked={checked} onChange={(e) => onChange(e.target.checked)} color="primary" />}
      label={
        <Box sx={{ ml: 0.5 }}>
          <Typography variant="body2" sx={{ fontWeight: 500 }}>{label}</Typography>
          {hint && <Typography variant="caption" color="text.secondary">{hint}</Typography>}
        </Box>
      }
      sx={{ mb: 1, alignItems: 'flex-start', display: 'flex' }}
    />
  );
}

export default function Settings() {
  const { settings, updateSetting, loading: settingsLoading } = useSettings();
  const [driverStatus, setDriverStatus] = useState('not_installed');
  const [loading,      setLoading]      = useState(null);
  const [driverResult, setDriverResult] = useState(null);
  const [autoStart,    setAutoStart]    = useState(false);
  const [winAccel,     setWinAccel]     = useState(false);
  const [winSpeed,     setWinSpeed]     = useState(10);
  const [snack,        setSnack]        = useState(null);
  const [listening,    setListening]    = useState(null); // 'startStop' | 'pause' | 'profilePrev' | 'profileNext' | null
  const [updateInfo,   setUpdateInfo]   = useState(null);
  const [updateError,  setUpdateError]  = useState('');
  const [checkingUpd,  setCheckingUpd]  = useState(false);
  const [middlemanConnected, setMiddlemanConnected] = useState(false);
  const [effectiveMode, setEffectiveMode] = useState('driver');

  const refreshDriver = async () => setDriverStatus(await window.api.getDriverStatus());
  const refreshStatus = async () => {
    const st = await window.api.getStatus();
    setAutoStart(!!st.autoStart);
    setMiddlemanConnected(!!st.middlemanConnected);
    setEffectiveMode(st.effectiveMode || 'driver');
  };

  useEffect(() => {
    refreshDriver();
    refreshStatus();
    window.api.getWindowsAccel().then((enabled) => setWinAccel(enabled));
    window.api.getWindowsMouseSpeed().then((val) => setWinSpeed(val));
    checkForUpdates();
    // Hardware connect/disconnect can happen anytime while this page is open —
    // poll status at the same cadence mouse-middleman.cjs scans for the device.
    const interval = setInterval(refreshStatus, 3000);
    return () => clearInterval(interval);
  }, []);

  const checkForUpdates = async () => {
    setCheckingUpd(true);
    setUpdateError('');
    try {
      const res = await window.api.getUpdateInfo();
      if (!res?.success) {
        setUpdateInfo({ currentVersion: res?.currentVersion || 'unknown', updateAvailable: false });
        setUpdateError(res?.error || 'Could not check for updates.');
      } else {
        setUpdateInfo(res);
      }
    } catch (e) {
      setUpdateInfo(null);
      setUpdateError(e.message || 'Could not check for updates.');
    } finally {
      setCheckingUpd(false);
    }
  };

  const openLatestRelease = async () => {
    const url = updateInfo?.downloadUrl || updateInfo?.releaseUrl;
    if (!url) return;
    const ok = await window.api.openExternalUrl(url);
    if (!ok) {
      setSnack({ type: 'error', msg: 'Could not open release link.' });
    }
  };

  const handleWinAccel = async (checked) => {
    const ok = await window.api.setWindowsAccel(checked);
    if (ok) {
      setWinAccel(checked);
      setSnack({ type: 'success', msg: `Windows acceleration ${checked ? 'enabled' : 'disabled'}.` });
    } else {
      setSnack({ type: 'error', msg: 'Failed to update Windows settings.' });
    }
  };

  const handleWinSpeed = async (val) => {
    setWinSpeed(val);
    await window.api.setWindowsMouseSpeed(val);
  };

  useEffect(() => {
    if (!listening) return;
    const onKey = (e) => {
      e.preventDefault();
      if (e.key === 'Escape') { setListening(null); return; }
      
      const parts = [];
      if (e.ctrlKey || e.metaKey) parts.push('CommandOrControl');
      if (e.altKey)   parts.push('Alt');
      if (e.shiftKey) parts.push('Shift');
      
      if (['Control', 'Shift', 'Alt', 'Meta'].includes(e.key)) return;
      
      let key = e.key;
      if (key === ' ') key = 'Space';
      if (key.length === 1) key = key.toUpperCase();
      // Handle some special keys to match Electron's naming
      if (key === 'ArrowUp') key = 'Up';
      if (key === 'ArrowDown') key = 'Down';
      if (key === 'ArrowLeft') key = 'Left';
      if (key === 'ArrowRight') key = 'Right';

      parts.push(key);
      const combo = parts.join('+');
      
      const hotkeyKey = {
        startStop: 'Hotkey_StartStop',
        pause: 'Hotkey_Pause',
        profilePrev: 'Hotkey_ProfilePrev',
        profileNext: 'Hotkey_ProfileNext',
      }[listening];
      if (hotkeyKey) updateSetting(hotkeyKey, combo);
      setListening(null);
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [listening, updateSetting]);

  const clearHotkey = (type) => {
    const hotkeyKey = {
      startStop: 'Hotkey_StartStop',
      pause: 'Hotkey_Pause',
      profilePrev: 'Hotkey_ProfilePrev',
      profileNext: 'Hotkey_ProfileNext',
    }[type];
    if (hotkeyKey) updateSetting(hotkeyKey, '');
  };

  const act = async (action) => {
    setLoading(action); setDriverResult(null);
    try {
      const r = action === 'install'
        ? await window.api.installDriver()
        : await window.api.uninstallDriver();
      if (r.success) {
        setDriverStatus(r.status);
        setDriverResult({ type: 'success', msg: action === 'install'
          ? 'Driver installed. A reboot may be required before it activates.'
          : 'Driver uninstall queued. Reboot to fully remove the driver files.' });
      } else {
        setDriverResult({ type: 'error', msg: r.error || 'Operation failed.' });
      }
    } catch (e) { setDriverResult({ type: 'error', msg: e.message }); }
    finally { setLoading(null); }
  };

  const handleAutoStart = async (checked) => {
    setAutoStart(await window.api.setAutostart(checked));
  };

  if (!settings || settingsLoading) return (
    <Box sx={{ display: 'flex', justifyContent: 'center', pt: 8 }}><CircularProgress /></Box>
  );

  const hotkeys = {
    startStop: settings.Hotkey_StartStop,
    pause:     settings.Hotkey_Pause,
    profilePrev: settings.Hotkey_ProfilePrev,
    profileNext: settings.Hotkey_ProfileNext,
  };

  const cfg = DRIVER_STATUS[driverStatus] || { color: 'default', label: driverStatus, Icon: ErrorIcon };

  return (
    <Box sx={{ p: 3 }}>
      {/* Input Method */}
      <Paper sx={{ p: 3, mb: 3 }}>
        <Typography variant="h6" sx={{ mb: 0.5 }}>Input Method</Typography>
        <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 2 }}>
          How mouse transforms get applied: the Interception driver (software, kernel-level) or
          the RP2040 hardware middleman (a physical device that applies transforms itself — no
          driver needed). Auto uses hardware when it's plugged in and identifies, otherwise falls
          back to the driver.
        </Typography>

        <Box sx={{ display: 'flex', alignItems: 'center', gap: 1.5, mb: 2 }}>
          {effectiveMode === 'hardware' ? <Usb color="success" fontSize="small" /> : <Memory color={middlemanConnected ? 'success' : 'disabled'} fontSize="small" />}
          <Chip
            size="small"
            color={effectiveMode === 'hardware' ? 'success' : 'default'}
            variant="outlined"
            label={`Currently using: ${effectiveMode === 'hardware' ? 'RP2040 Hardware' : 'Interception Driver'}`}
          />
          <Chip
            size="small"
            color={middlemanConnected ? 'success' : 'default'}
            variant={middlemanConnected ? 'filled' : 'outlined'}
            label={middlemanConnected ? 'Hardware Detected' : 'Hardware Not Detected'}
          />
        </Box>

        <FormControl>
          <RadioGroup
            value={settings.Input_Mode}
            onChange={(e) => updateSetting('Input_Mode', e.target.value)}
          >
            <FormControlLabel value="auto" control={<Radio size="small" />} label={
              <Box sx={{ ml: 0.5 }}>
                <Typography variant="body2" sx={{ fontWeight: 500 }}>Auto (recommended)</Typography>
                <Typography variant="caption" color="text.secondary">Prefer hardware if detected, else use the driver</Typography>
              </Box>
            } />
            <FormControlLabel value="hardware" control={<Radio size="small" />} label={
              <Box sx={{ ml: 0.5 }}>
                <Typography variant="body2" sx={{ fontWeight: 500 }}>RP2040 Hardware</Typography>
                <Typography variant="caption" color="text.secondary">Always use the hardware middleman, even if not currently detected</Typography>
              </Box>
            } />
            <FormControlLabel value="driver" control={<Radio size="small" />} label={
              <Box sx={{ ml: 0.5 }}>
                <Typography variant="body2" sx={{ fontWeight: 500 }}>Interception Driver</Typography>
                <Typography variant="caption" color="text.secondary">Always use the software driver, even if hardware is plugged in</Typography>
              </Box>
            } />
          </RadioGroup>
        </FormControl>
      </Paper>

      {/* Experimental */}
      <Paper sx={{ p: 3, mb: 3, opacity: effectiveMode === 'hardware' ? 1 : 0.5 }}>
        <Typography variant="h6" sx={{ mb: 0.5 }}>Experimental</Typography>
        <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 2 }}>
          Early features for the RP2040 hardware middleman — require Input Method above to be
          actively using hardware ({effectiveMode === 'hardware' ? 'currently is' : 'currently isn’t'}).
        </Typography>

        <ToggleRow
          label="Pin Polling Rate"
          hint="Guarantees a minimum HID report rate by sending zero-delta keepalive reports whenever the mouse itself has nothing new, instead of leaving the USB link idle between real movements. 1000Hz is the hardware ceiling — RP2040's native USB is Full-Speed only."
          checked={!!settings.Pin_Rate_Enabled}
          onChange={(val) => updateSetting('Pin_Rate_Enabled', val)}
          disabled={effectiveMode !== 'hardware'}
        />

        <FormControl disabled={effectiveMode !== 'hardware' || !settings.Pin_Rate_Enabled} sx={{ ml: 0.5, mt: 0.5 }}>
          <RadioGroup
            row
            value={String(settings.Pin_Rate_Hz)}
            onChange={(e) => updateSetting('Pin_Rate_Hz', parseInt(e.target.value))}
          >
            <FormControlLabel value="500" control={<Radio size="small" />} label="500 Hz" />
            <FormControlLabel value="1000" control={<Radio size="small" />} label="1000 Hz" />
          </RadioGroup>
        </FormControl>
      </Paper>

      {/* Driver */}
      <Paper sx={{ p: 3, mb: 3 }}>
        <Box sx={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', mb: 2 }}>
          <Typography variant="h6">Interception Driver</Typography>
          <Tooltip title="Refresh status">
            <IconButton size="small" onClick={refreshDriver} sx={{ color: 'text.secondary' }}>
              <Refresh fontSize="small" />
            </IconButton>
          </Tooltip>
        </Box>

        <Box sx={{ display: 'flex', alignItems: 'center', gap: 1.5, mb: 2.5 }}>
          <cfg.Icon color={cfg.color} fontSize="small" />
          <Chip size="small" color={cfg.color} variant="outlined" label={cfg.label} />
        </Box>

        <Alert severity="info" sx={{ mb: 2.5, fontSize: '0.8rem' }}>
          Optional — only needed if you're not using the RP2040 hardware middleman. Kernel-level
          mouse capture. Requires Secure Boot <strong>disabled</strong> and a reboot to activate.
        </Alert>

        <Box sx={{ display: 'flex', gap: 2, flexWrap: 'wrap' }}>
          <Button variant="contained" color="primary"
            startIcon={loading === 'install' ? <CircularProgress size={15} color="inherit" /> : <Download />}
            onClick={() => act('install')} disabled={!!loading || driverStatus === 'installed'}>
            Install Driver
          </Button>
          <Button variant="outlined" color="error"
            startIcon={loading === 'uninstall' ? <CircularProgress size={15} color="inherit" /> : <DeleteOutline />}
            onClick={() => act('uninstall')} disabled={!!loading || driverStatus === 'not_installed'}>
            Uninstall Driver
          </Button>
        </Box>

        {driverResult && <Alert severity={driverResult.type} sx={{ mt: 2 }}>{driverResult.msg}</Alert>}
      </Paper>

      {/* Global Hotkeys */}
      <Paper sx={{ p: 3, mb: 3 }}>
        <Typography variant="h6" sx={{ mb: 0.5 }}>Global Hotkeys</Typography>
        <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 3 }}>
          System-wide shortcuts to control the application while it's in the background.
        </Typography>

        <HotkeyRow
          label="Start / Stop Program"
          value={hotkeys.startStop}
          listening={listening === 'startStop'}
          onBind={() => setListening('startStop')}
          onClear={() => clearHotkey('startStop')}
        />
        <HotkeyRow
          label="Pause / Resume Randomizer"
          value={hotkeys.pause}
          listening={listening === 'pause'}
          onBind={() => setListening('pause')}
          onClear={() => clearHotkey('pause')}
        />
        <HotkeyRow
          label="Previous Profile"
          value={hotkeys.profilePrev}
          listening={listening === 'profilePrev'}
          onBind={() => setListening('profilePrev')}
          onClear={() => clearHotkey('profilePrev')}
        />
        <HotkeyRow
          label="Next Profile"
          value={hotkeys.profileNext}
          listening={listening === 'profileNext'}
          onBind={() => setListening('profileNext')}
          onClear={() => clearHotkey('profileNext')}
        />

        {listening && (
          <Typography variant="caption" color="text.secondary" display="block" sx={{ mt: 2 }}>
            Esc to cancel
          </Typography>
        )}
      </Paper>

      {/* Mouse */}
      <Paper sx={{ p: 3, mb: 3 }}>
        <Typography variant="h6" sx={{ mb: 0.5 }}>Mouse Calibration</Typography>
        <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 3 }}>
          App-specific calibration for acceleration and visualization.
        </Typography>

        <Box sx={{ display: 'flex', alignItems: 'center', gap: 2, flexWrap: 'wrap' }}>
          <TextField
            type="number"
            label="DPI"
            value={settings.Mouse_DPI}
            onChange={(e) => {
              const v = parseInt(e.target.value);
              if (!isNaN(v) && v >= 100) updateSetting('Mouse_DPI', v);
            }}
            inputProps={{ min: 100, max: 32000, step: 100 }}
            size="small"
            sx={{ width: 140 }}
          />
          <Typography variant="caption" color="text.secondary">
            Used for mm/s calculation on the chart. Common: 400 · 800 · 1600 · 3200
          </Typography>
        </Box>
      </Paper>

      {/* Windows Mouse Settings */}
      <Paper sx={{ p: 3, mb: 3 }}>
        <Typography variant="h6" sx={{ mb: 0.5 }}>Windows Mouse Settings</Typography>
        <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 3 }}>
          Direct system-level controls (applied instantly to Windows).
        </Typography>

        <ToggleRow
          label="Enhance Pointer Precision"
          hint="Toggle built-in Windows mouse acceleration"
          checked={winAccel}
          onChange={handleWinAccel}
        />

        <Box sx={{ mt: 3 }}>
          <SliderRow
            label="Pointer Speed"
            hint="Base Windows mouse sensitivity (1-20)"
            value={winSpeed}
            onChange={handleWinSpeed}
            min={1} max={20} step={1}
            marks={[ { value: 10, label: 'Default' } ]}
          />
        </Box>
      </Paper>

      {/* Application */}
      <Paper sx={{ p: 3, mb: 3 }}>
        <Typography variant="h6" sx={{ mb: 2 }}>Application</Typography>
        <ToggleRow
          label="Start with Windows"
          hint="Launch automatically when you log in"
          checked={autoStart}
          onChange={handleAutoStart}
        />
        <ToggleRow
          label="Notifications"
          hint="Show profile switch and engine state notifications"
          checked={settings.Notifications_Enabled !== false}
          onChange={(checked) => updateSetting('Notifications_Enabled', checked)}
        />
      </Paper>

      {/* Updates */}
      <Paper sx={{ p: 3 }}>
        <Box sx={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 2, mb: 1 }}>
          <Typography variant="h6">Updates</Typography>
          <Button
            size="small"
            variant="outlined"
            startIcon={checkingUpd ? <CircularProgress size={14} color="inherit" /> : <Refresh />}
            onClick={checkForUpdates}
            disabled={checkingUpd}
          >
            Check Now
          </Button>
        </Box>

        <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 2 }}>
          Checks latest GitHub release for this repository.
        </Typography>

        {updateInfo && (
          <Box sx={{ mb: 2 }}>
            <Typography variant="body2" sx={{ mb: 0.5 }}>
              Current: <strong>v{updateInfo.currentVersion || 'unknown'}</strong>
            </Typography>
            <Typography variant="body2" color="text.secondary">
              Latest: <strong>v{updateInfo.latestVersion || updateInfo.currentVersion || 'unknown'}</strong>
            </Typography>
          </Box>
        )}

        {updateError && <Alert severity="warning" sx={{ mb: 2 }}>{updateError}</Alert>}

        {updateInfo?.updateAvailable ? (
          <Alert severity="info" sx={{ mb: 2 }}>
            A newer version is available on GitHub releases.
          </Alert>
        ) : updateInfo ? (
          <Alert severity="success" sx={{ mb: 2 }}>
            You are on the latest version.
          </Alert>
        ) : null}

        <Box sx={{ display: 'flex', gap: 1.5, flexWrap: 'wrap' }}>
          <Button
            variant="contained"
            onClick={openLatestRelease}
            disabled={!updateInfo?.downloadUrl}
          >
            Download Latest
          </Button>
          <Button
            variant="text"
            onClick={() => window.api.openExternalUrl(`https://github.com/${updateInfo?.repo || 'DevTheDiv/the.mouse.app'}/releases`)}
          >
            View Releases
          </Button>
        </Box>
      </Paper>

      <Snackbar open={!!snack} autoHideDuration={5000} onClose={() => setSnack(null)} anchorOrigin={{ vertical: 'top', horizontal: 'center' }}>
        <Alert severity={snack?.type} onClose={() => setSnack(null)}>{snack?.msg}</Alert>
      </Snackbar>
    </Box>
  );
}
