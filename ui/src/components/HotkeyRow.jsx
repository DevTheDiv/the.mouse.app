import React from 'react';
import { Box, Typography, Button } from '@mui/material';

export default function HotkeyRow({ label, value, listening, onBind, onClear }) {
  return (
    <Box sx={{ mb: 4 }}>
      <Typography variant="subtitle2" sx={{ mb: 1 }}>{label}</Typography>
      <Box sx={{ display: 'flex', alignItems: 'center', gap: 1.5, flexWrap: 'wrap' }}>
        <Box sx={{
          px: 2.5, py: 1, borderRadius: 1, border: '1px solid',
          borderColor: listening ? 'primary.main' : 'rgba(255,255,255,0.15)',
          bgcolor: listening ? 'rgba(0,229,255,0.08)' : 'rgba(255,255,255,0.03)',
          minWidth: 160, textAlign: 'center', cursor: 'default',
        }}>
          <Typography variant="body2" sx={{ fontFamily: 'monospace', fontWeight: 700 }}
            color={listening ? 'primary.main' : value ? 'text.primary' : 'text.disabled'}>
            {listening ? 'press keys…' : value || 'None'}
          </Typography>
        </Box>
        <Button size="small" variant="outlined" onClick={onBind} disabled={!!listening}>
          {value ? 'Rebind' : 'Bind'}
        </Button>
        {value && (
          <Button size="small" variant="outlined" color="error" onClick={onClear} disabled={!!listening}>
            Clear
          </Button>
        )}
      </Box>
    </Box>
  );
}
