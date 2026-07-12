import React from 'react';
import { Box, Typography, Slider } from '@mui/material';

export default function SliderRow({ label, hint, value, onChange, min, max, step, marks, disabled, format }) {
  const display = format ? format(value) : value;
  return (
    <Box sx={{ mb: 3, opacity: disabled ? 0.5 : 1 }}>
      <Box sx={{ display: 'flex', justifyContent: 'space-between', mb: 1 }}>
        <Box>
          <Typography variant="body2" sx={{ fontWeight: 500 }}>{label}</Typography>
          {hint && <Typography variant="caption" color="text.secondary">{hint}</Typography>}
        </Box>
        <Typography variant="body2" color="primary.main" sx={{ fontWeight: 700, minWidth: 40, textAlign: 'right' }}>
          {display}
        </Typography>
      </Box>
      <Slider value={value} onChange={(_, v) => onChange(v)} min={min} max={max} step={step} marks={marks} color="primary" disabled={disabled} />
    </Box>
  );
}
