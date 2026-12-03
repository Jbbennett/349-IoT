const ADC_MAX = 4095;
const HISTORY_LIMIT = 120;
const HISTORY_WINDOW_MS = 60_000;
const REFRESH_INTERVAL_MS = 500;
const SENSOR_COLORS = ['#d3fb75', '#73e5bd', '#7caeff', '#ff9a79'];
const SENSOR_POSITIONS = ['Top left', 'Top right', 'Bottom left', 'Bottom right'];
const el = (id) => document.getElementById(id);
const history = [];
let refreshInProgress = false;

function formatDuration(milliseconds) {
  const totalSeconds = Math.floor(milliseconds / 1000);
  const days = Math.floor(totalSeconds / 86_400);
  const hours = Math.floor((totalSeconds % 86_400) / 3600);
  const minutes = Math.floor((totalSeconds % 3600) / 60);
  const seconds = totalSeconds % 60;
  const pad = (value) => String(value).padStart(2, '0');

  if (days > 0) {
    return `${days}d ${pad(hours)}h ${pad(minutes)}m`;
  }
  if (hours > 0) {
    return `${hours}h ${pad(minutes)}m ${pad(seconds)}s`;
  }
  return `${minutes}m ${pad(seconds)}s`;
}

function formatAge(milliseconds) {
  if (!Number.isFinite(milliseconds) || milliseconds < 0) {
    return 'Age unavailable';
  }
  if (milliseconds < 1000) {
    return 'just now';
  }
  const seconds = Math.floor(milliseconds / 1000);
  if (seconds < 60) {
    return `${seconds}s ago`;
  }
  const minutes = Math.floor(seconds / 60);
  return `${minutes}m ago`;
}

function setConnectionStatus(label, online) {
  el('status').textContent = label;
  el('status-indicator').className =
    `connection-indicator ${online ? 'online' : 'offline'}`;
}

function setAngle(name, degrees) {
  el(name).textContent = degrees.toFixed(1);
  const percent = Math.max(0, Math.min(100, (degrees / 180) * 100));
  el(`${name}-bar`).style.width = `${percent}%`;
  el(`${name}-bar`).parentElement.setAttribute('aria-valuenow', degrees.toFixed(1));
}

function updateSensors(readings) {
  readings.forEach((value, index) => {
    el(`ldr${index}`).textContent = value.toLocaleString();
    el(`ldr${index}-percent`).textContent =
      `${((value / ADC_MAX) * 100).toFixed(1)}%`;
    el(`ldr${index}-bar`).style.width = `${(value / ADC_MAX) * 100}%`;
  });

  updateLightBalance(readings);

  const mean = readings.reduce((total, value) => total + value, 0) / readings.length;
  const spread = Math.max(...readings) - Math.min(...readings);
  el('mean').textContent = Math.round(mean).toLocaleString();
  el('spread').textContent = spread.toLocaleString();
}

function updateLightBalance(readings) {
  const total = readings.reduce((sum, value) => sum + value, 0);
  const marker = el('balance-marker');
  const map = el('balance-map');

  if (total === 0) {
    marker.style.left = '50%';
    marker.style.top = '50%';
    el('balance-summary').textContent = 'No sensor response detected.';
    el('horizontal-balance').textContent = 'No response';
    el('vertical-balance').textContent = 'No response';
    map.setAttribute('aria-label', 'Relative sensor response center; all readings are zero.');
    return;
  }

  const left = readings[0] + readings[2];
  const right = readings[1] + readings[3];
  const top = readings[0] + readings[1];
  const bottom = readings[2] + readings[3];
  const horizontalOffset = (right - left) / total;
  const verticalOffset = (bottom - top) / total;
  const strongestResponse = Math.max(...readings);
  const strongestIndexes = readings.reduce((indexes, value, index) => {
    if (value === strongestResponse) {
      indexes.push(index);
    }
    return indexes;
  }, []);
  const horizontalBias = Math.abs(horizontalOffset * 100).toFixed(1);
  const verticalBias = Math.abs(verticalOffset * 100).toFixed(1);
  const horizontalDirection = horizontalOffset === 0
    ? 'Centered'
    : `${horizontalOffset > 0 ? 'Right' : 'Left'} ${horizontalBias}%`;
  const verticalDirection = verticalOffset === 0
    ? 'Centered'
    : `${verticalOffset > 0 ? 'Bottom' : 'Top'} ${verticalBias}%`;
  const strongestSummary = strongestIndexes.length === readings.length
    ? 'All four sensor responses are equal.'
    : strongestIndexes.length === 1
      ? `Strongest sensor response: ${SENSOR_POSITIONS[strongestIndexes[0]]}.`
      : `Strongest sensor response is shared by ${strongestIndexes.map((index) => SENSOR_POSITIONS[index]).join(' and ')}.`;

  marker.style.left = `${50 + horizontalOffset * 40}%`;
  marker.style.top = `${50 + verticalOffset * 40}%`;
  el('balance-summary').textContent = strongestSummary;
  el('horizontal-balance').textContent = horizontalDirection;
  el('vertical-balance').textContent = verticalDirection;
  map.setAttribute(
    'aria-label',
    `Relative sensor response center. ${horizontalDirection} horizontally, ${verticalDirection} vertically.`,
  );
}

function drawHistory() {
  const canvas = el('history-chart');
  const bounds = canvas.getBoundingClientRect();
  if (bounds.width === 0 || bounds.height === 0) {
    return;
  }

  const pixelRatio = Math.min(window.devicePixelRatio || 1, 2);
  canvas.width = Math.round(bounds.width * pixelRatio);
  canvas.height = Math.round(bounds.height * pixelRatio);
  const context = canvas.getContext('2d');
  context.setTransform(pixelRatio, 0, 0, pixelRatio, 0, 0);

  const width = bounds.width;
  const height = bounds.height;
  const plot = { left: 36, right: width - 8, top: 8, bottom: height - 23 };
  const plotWidth = plot.right - plot.left;
  const plotHeight = plot.bottom - plot.top;
  const now = Date.now();
  const start = now - HISTORY_WINDOW_MS;

  context.clearRect(0, 0, width, height);
  context.font = '9px "DM Mono", monospace';
  context.textBaseline = 'middle';

  [0, 2048, ADC_MAX].forEach((value) => {
    const y = plot.bottom - (value / ADC_MAX) * plotHeight;
    context.beginPath();
    context.strokeStyle = '#26333a';
    context.lineWidth = 1;
    context.moveTo(plot.left, y);
    context.lineTo(plot.right, y);
    context.stroke();
    context.fillStyle = '#728087';
    context.textAlign = 'right';
    context.fillText(value === 2048 ? '2k' : value === ADC_MAX ? '4k' : '0', plot.left - 8, y);
  });

  [
    { fraction: 0, label: '−60s' },
    { fraction: 0.5, label: '−30s' },
    { fraction: 1, label: 'now' },
  ].forEach(({ fraction, label }) => {
    const x = plot.left + fraction * plotWidth;
    context.beginPath();
    context.strokeStyle = '#202c32';
    context.moveTo(x, plot.top);
    context.lineTo(x, plot.bottom);
    context.stroke();
    context.fillStyle = '#728087';
    context.textAlign = fraction === 1 ? 'right' : fraction === 0 ? 'left' : 'center';
    context.fillText(label, x, height - 8);
  });

  const recent = history.filter((sample) => sample.at >= start);
  recent.forEach((sample, sampleIndex) => {
    sample.readings.forEach((reading, sensorIndex) => {
      const x = plot.left + ((sample.at - start) / HISTORY_WINDOW_MS) * plotWidth;
      const y = plot.bottom - (reading / ADC_MAX) * plotHeight;
      if (sampleIndex === 0) {
        context.beginPath();
        context.arc(x, y, 2.5, 0, Math.PI * 2);
        context.fillStyle = SENSOR_COLORS[sensorIndex];
        context.fill();
      }
    });
  });

  SENSOR_COLORS.forEach((color, sensorIndex) => {
    context.beginPath();
    let hasPoint = false;
    recent.forEach((sample) => {
      const x = plot.left + ((sample.at - start) / HISTORY_WINDOW_MS) * plotWidth;
      const y = plot.bottom - (sample.readings[sensorIndex] / ADC_MAX) * plotHeight;
      if (hasPoint) {
        context.lineTo(x, y);
      } else {
        context.moveTo(x, y);
        hasPoint = true;
      }
    });
    if (hasPoint) {
      context.strokeStyle = color;
      context.lineWidth = 1.8;
      context.lineJoin = 'round';
      context.lineCap = 'round';
      context.stroke();
    }
  });

  if (recent.length === 0) {
    context.fillStyle = '#829096';
    context.textAlign = 'center';
    context.fillText('Waiting for live readings', (plot.left + plot.right) / 2, (plot.top + plot.bottom) / 2);
  }
}

function validateTelemetry(data) {
  return data &&
    Array.isArray(data.ldr) &&
    data.ldr.length === 4 &&
    data.ldr.every((value) => Number.isInteger(value) && value >= 0 && value <= ADC_MAX) &&
    Number.isFinite(data.elevation_deg) &&
    Number.isFinite(data.azimuth_deg) &&
    Number.isFinite(data.sample_count) &&
    Number.isFinite(data.uptime_ms);
}

async function refresh() {
  if (refreshInProgress) {
    return;
  }
  refreshInProgress = true;
  const button = el('refresh');
  button.disabled = true;

  try {
    const response = await fetch('/api/status', { cache: 'no-store' });
    if (!response.ok) {
      throw new Error(`The telemetry API returned HTTP ${response.status}`);
    }

    const data = await response.json();
    if (!validateTelemetry(data)) {
      throw new Error('The telemetry API returned an invalid status payload');
    }

    const testMode = data.test_mode === true;
    el('telemetry-source-label').textContent =
      testMode ? 'SIMULATED TEST DATA' : 'ESP32 TELEMETRY';
    el('telemetry-source').classList.toggle('test-mode', testMode);

    const hasSamples = data.sample_count > 0;
    const online = data.online === true;
    if (hasSamples) {
      setAngle('elevation', data.elevation_deg);
      setAngle('azimuth', data.azimuth_deg);
      updateSensors(data.ldr);
      el('samples').textContent = Math.floor(data.sample_count).toLocaleString();
      el('uptime').textContent = formatDuration(data.uptime_ms);
      el('chart-description').textContent =
        `Latest readings — ${SENSOR_POSITIONS.map((position, index) => `${position}: ${data.ldr[index].toLocaleString()}`).join(' · ')}`;

      if (online) {
        history.push({ at: Date.now(), readings: [...data.ldr] });
        if (history.length > HISTORY_LIMIT) {
          history.shift();
        }
      }
    } else {
      el('link-state').textContent = 'Waiting';
    }

    if (hasSamples) {
      const age = Number.isFinite(data.age_ms)
        ? data.age_ms
        : Number.isFinite(data.received_at_ms)
          ? Math.max(0, Date.now() - data.received_at_ms)
          : null;
      setConnectionStatus(online ? 'Tracking live' : 'Telemetry stale', online);
      el('updated').textContent = `Last reading ${formatAge(age)}`;
      el('link-state').textContent = online ? 'Online' : 'Stale';
    } else {
      setConnectionStatus('Waiting for telemetry', false);
      el('updated').textContent = 'No sensor samples received yet';
      el('link-state').textContent = 'Waiting';
    }

    drawHistory();
  } catch (error) {
    const detail = error instanceof Error ? error.message : 'Unknown network error';
    setConnectionStatus('Dashboard unavailable', false);
    el('updated').textContent = detail;
    el('link-state').textContent = 'Unavailable';
    console.error('Could not refresh solar tracker telemetry:', error);
  } finally {
    refreshInProgress = false;
    button.disabled = false;
  }
}

el('refresh').addEventListener('click', refresh);
window.addEventListener('resize', drawHistory);
refresh();
window.setInterval(refresh, REFRESH_INTERVAL_MS);
