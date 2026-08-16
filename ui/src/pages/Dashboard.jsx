import React, { useState, useEffect, useCallback } from 'react';
import {
  Box, Typography, Button, Chip, Paper, Alert, Snackbar, CircularProgress,
} from '@mui/material';
import { PlayArrow, Stop, Usb } from '@mui/icons-material';

export default function Dashboard() {
  const [status,       setStatus]       = useState('stopped');
  const [driverStatus, setDriverStatus] = useState('not_installed');
  const [effectiveMode, setEffectiveMode] = useState('driver');
  const [middlemanConnected, setMiddlemanConnected] = useState(false);
  const [tools,        setTools]        = useState({ randomizer: true, xy: true, accel: false, angle: false, snap: false });
  const [error,        setError]        = useState(null);
  const [loading,      setLoading]      = useState(false);
  const [liveSens,     setLiveSens]     = useState({ x: 1.0, y: 1.0, paused: false, randomizerEnabled: false, xyEnabled: false, accelEnabled: false, angleEnabled: false, snapEnabled: false, mousePollHz: 0, devicePollHz: 0 });

  const isRunning = status === 'running';
  const isHardwareMode = effectiveMode === 'hardware';
  // Hardware mode: Start requires a device to push config to. Driver mode: Start requires the
  // Interception driver installed & active. Either way, "can we actually apply transforms".
  const canStart = isHardwareMode ? middlemanConnected : driverStatus === 'installed';

  const load = useCallback(async () => {
    try {
      const [st, raw, accel] = await Promise.all([
        window.api.getStatus(), window.api.getSettings(), window.api.getAccelCurve(),
      ]);
      setStatus(st.processStatus);
      setDriverStatus(st.driverStatus);
      setEffectiveMode(st.effectiveMode || 'driver');
      setMiddlemanConnected(!!st.middlemanConnected);
      setTools({
        randomizer: raw.Randomizer_Enabled === '1' || (raw.Randomizer_Enabled === undefined),
        xy:         raw.XY_Enabled === '1',
        accel:      accel?.enabled ?? false,
        angle:      raw.Angle_Enabled === '1',
        snap:       raw.Snap_Enabled === '1',
      });
    } catch (e) { setError(e.message); }
  }, []);

  useEffect(() => {
    load();
    const offStatus = window.api.onProcessStatus((d) => setStatus(d.status));
    const offError  = window.api.onAppError((msg) => setError(msg));
    const offProfileChanged = window.api.onProfileChanged?.(() => load());
    const offLive   = window.api.onLiveSens((d) => {
      setLiveSens(d);
      setTools({ 
        randomizer: d.randomizerEnabled, 
        xy: d.xyEnabled, 
        accel: d.accelEnabled, 
        angle: d.angleEnabled,
        snap: d.snapEnabled
      });
    });
    // Hardware connect/disconnect can happen anytime — poll status at the
    // same cadence mouse-middleman.cjs scans for the device.
    const interval = setInterval(load, 3000);
    return () => { offStatus?.(); offError?.(); offProfileChanged?.(); offLive?.(); clearInterval(interval); };
  }, [load]);

  const handleStartStop = async () => {
    setLoading(true);
    try {
      if (isRunning) await window.api.stopApp();
      else           await window.api.startApp();
    } catch (e) { setError(e.message); }
    finally { setLoading(false); }
  };

  return (
    <Box sx={{ p: 4, display: 'flex', flexDirection: 'column', alignItems: 'center', justifyContent: 'center', minHeight: '90%' }}>
      <Box sx={{ textAlign: 'center', maxWidth: 450, width: '100%' }}>
        <Typography variant="h3" sx={{ fontWeight: 800, letterSpacing: 2, mb: 0.5, color: 'text.primary' }}>
          TheMouse.app
        </Typography>
        <Typography variant="body1" color="text.secondary" sx={{ mb: 6, letterSpacing: 1 }}>
          Mouse control tools for aim trainers
        </Typography>

        {/* Status indicator */}
        <Box sx={{
          width: 90, height: 90, borderRadius: '50%', mx: 'auto', mb: 4,
          display: 'flex', alignItems: 'center', justifyContent: 'center',
          bgcolor: isRunning ? 'rgba(0,230,118,0.05)' : 'rgba(255,255,255,0.02)',
          border: '1px solid',
          borderColor: isRunning ? 'success.main' : 'rgba(255,255,255,0.08)',
          boxShadow: isRunning ? '0 0 40px rgba(0,230,118,0.15)' : 'none',
          transition: 'all 0.4s ease',
        }}>
          <Box sx={{
            width: 18, height: 18, borderRadius: '50%',
            bgcolor: isRunning ? 'success.main' : 'rgba(255,255,255,0.1)',
            boxShadow: isRunning ? '0 0 12px rgba(0,230,118,0.8)' : 'none',
            transition: 'all 0.4s ease',
          }} />
        </Box>

        <Typography variant="h5" color={isRunning ? (liveSens.paused ? 'warning.main' : 'success.main') : 'text.secondary'}
          sx={{ mb: 5, fontWeight: 600, transition: 'color 0.3s', textTransform: 'uppercase', letterSpacing: 2 }}>
          {isRunning ? 'Active' : 'Inactive'}
        </Typography>

        {isRunning && (
          <Box sx={{ mb: 6, width: '100%' }}>
            <Typography variant="caption" color="text.secondary" sx={{ display: 'block', mb: 2, letterSpacing: 2, textTransform: 'uppercase', opacity: 0.7 }}>
              Live Multipliers
            </Typography>
            <Box sx={{ display: 'flex', gap: 3, justifyContent: 'center' }}>
              <Box sx={{ flex: 1, py: 2.5, px: 2, borderRadius: 2, border: '1px solid rgba(255,255,255,0.05)', bgcolor: 'rgba(255,255,255,0.01)' }}>
                <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 0.5 }}>X Axis</Typography>
                <Typography variant="h4" sx={{ fontWeight: 800, fontFamily: 'monospace', color: 'primary.main', letterSpacing: -1 }}>
                  {liveSens.x.toFixed(4)}
                </Typography>
              </Box>
              <Box sx={{ flex: 1, py: 2.5, px: 2, borderRadius: 2, border: '1px solid rgba(255,255,255,0.05)', bgcolor: 'rgba(255,255,255,0.01)' }}>
                <Typography variant="caption" color="text.secondary" display="block" sx={{ mb: 0.5 }}>Y Axis</Typography>
                <Typography variant="h4" sx={{ fontWeight: 800, fontFamily: 'monospace', color: 'primary.main', letterSpacing: -1 }}>
                  {liveSens.y.toFixed(4)}
                </Typography>
              </Box>
            </Box>
            {isHardwareMode && (
              <Box sx={{ display: 'flex', gap: 1.5, justifyContent: 'center', mt: 2 }}>
                <Chip icon={<Usb />} size="small" variant="outlined" label={`Mouse: ${liveSens.mousePollHz || 0} Hz`} />
                <Chip icon={<Usb />} size="small" variant="outlined" label={`Device: ${liveSens.devicePollHz || 0} Hz`} />
              </Box>
            )}
          </Box>
        )}

        <Box sx={{ mb: 6, display: 'inline-flex', flexDirection: 'column', alignItems: 'center' }}>
          <Button
            variant={isRunning ? 'outlined' : 'contained'}
            color={isRunning ? 'error' : 'primary'}
            size="large"
            onClick={handleStartStop}
            disabled={loading || (!isRunning && !canStart)}
            startIcon={loading ? <CircularProgress size={20} color="inherit" /> : isRunning ? <Stop /> : <PlayArrow />}
            sx={{
              px: 8, py: 2, fontSize: '1.2rem', minWidth: 240, borderRadius: 3, mb: 2,
              fontWeight: 700,
              boxShadow: !isRunning && canStart ? '0 8px 24px rgba(0,229,255,0.2)' : 'none',
              transition: 'all 0.3s ease',
              '&:hover': {
                transform: 'translateY(-2px)',
                boxShadow: !isRunning && canStart ? '0 12px 32px rgba(0,229,255,0.3)' : 'none',
              }
            }}
          >
            {loading ? '...' : isRunning ? 'Stop' : 'Start'}
          </Button>

          <Box sx={{ display: 'flex', alignItems: 'center', gap: 1.5 }}>
            <Box sx={{
              width: 10, height: 10, borderRadius: '50%',
              bgcolor: canStart ? 'success.main' : 'error.main',
              boxShadow: canStart ? '0 0 10px rgba(0,230,118,0.5)' : 'none'
            }} />
            <Typography variant="caption" sx={{ color: 'text.secondary', fontWeight: 600, letterSpacing: 1, textTransform: 'uppercase' }}>
              {isHardwareMode
                ? `Hardware ${middlemanConnected ? 'Connected' : 'Not Detected'}`
                : `Driver ${driverStatus === 'installed' ? 'Ready' : 'Missing'}`}
            </Typography>
          </Box>

          {!canStart && !isRunning && (
            <Typography variant="caption" color="error.main" sx={{ mt: 1.5, display: 'block', maxWidth: 240, fontWeight: 500 }}>
              {isHardwareMode
                ? 'Plug in the RP2040 hardware, or switch to the driver in Settings'
                : 'Installation required in Settings'}
            </Typography>
          )}
        </Box>

        {/* Active tools */}
        <Box sx={{ 
          display: 'flex', gap: 1.5, justifyContent: 'center', flexWrap: 'wrap', pt: 4, 
          borderTop: '1px solid', borderColor: 'rgba(255,255,255,0.08)',
          width: '100%'
        }}>
          <Typography variant="caption" sx={{ width: '100%', mb: 1.5, color: 'text.disabled', textTransform: 'uppercase', letterSpacing: 2, fontWeight: 700, fontSize: '0.7rem' }}>
            Active Modules
          </Typography>
          {[
            { key: 'randomizer', label: 'Randomizer' },
            { key: 'xy',         label: 'X/Y Decoupling' },
            { key: 'accel',      label: 'Accel Curve' },
            { key: 'angle',      label: 'Angle' },
            { key: 'snap',       label: 'Snap' },
          ].map(({ key, label }) => (
            <Chip
              key={key}
              size="small"
              variant={tools[key] ? 'filled' : 'outlined'}
              color={tools[key] ? 'primary' : 'default'}
              label={label}
              sx={{ fontSize: '0.7rem', height: 24, px: 1, opacity: tools[key] ? 1 : 0.4, fontWeight: 600 }}
            />
          ))}
        </Box>
      </Box>

      <Snackbar open={!!error} autoHideDuration={7000} onClose={() => setError(null)} anchorOrigin={{ vertical: 'top', horizontal: 'center' }}>
        <Alert severity="error" onClose={() => setError(null)}>{error}</Alert>
      </Snackbar>
    </Box>
  );
}
