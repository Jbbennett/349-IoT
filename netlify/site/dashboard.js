const el = (id) => document.getElementById(id);

async function refresh() {
  try {
    const response = await fetch('/api/status', { cache: 'no-store' });
    if (!response.ok) {
      throw new Error(`HTTP ${response.status}`);
    }

    const data = await response.json();
    el('status').textContent = data.online
      ? 'Tracking data live'
      : 'Waiting for ESP32 telemetry';
    el('status').className = data.online ? 'online' : 'offline';
    el('elevation').textContent = `${data.elevation_deg.toFixed(1)}°`;
    el('azimuth').textContent = `${data.azimuth_deg.toFixed(1)}°`;
    data.ldr.forEach((value, index) => {
      el(`ldr${index}`).textContent = value;
    });
    el('samples').textContent = data.sample_count.toLocaleString();
  } catch {
    el('status').textContent = 'Dashboard update failed';
    el('status').className = 'offline';
  }
}

refresh();
setInterval(refresh, 1000);
