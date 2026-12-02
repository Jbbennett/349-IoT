import { getStore } from "@netlify/blobs";

const STORE_NAME = "solar-tracker";
const TELEMETRY_KEY = "latest";
const MAX_AGE_MS = 3000;

function json(response, status = 200) {
  return new Response(JSON.stringify(response), {
    status,
    headers: {
      "Content-Type": "application/json",
      "Cache-Control": "no-store",
      "Access-Control-Allow-Origin": "*",
    },
  });
}

function isValidTelemetry(body) {
  if (!body || !Array.isArray(body.ldr) || body.ldr.length !== 4) {
    return false;
  }

  return body.ldr.every((value) =>
    Number.isInteger(value) && value >= 0 && value <= 4095
  ) &&
    Number.isInteger(body.elevation_position) &&
    body.elevation_position >= 0 &&
    body.elevation_position <= 1000 &&
    Number.isInteger(body.azimuth_position) &&
    body.azimuth_position >= 0 &&
    body.azimuth_position <= 1000 &&
    (body.test_mode === undefined || typeof body.test_mode === "boolean");
}

export default async (request) => {
  if (request.method === "OPTIONS") {
    return new Response(null, {
      status: 204,
      headers: {
        "Access-Control-Allow-Origin": "*",
        "Access-Control-Allow-Headers": "Content-Type, Authorization",
        "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
      },
    });
  }

  if (request.method === "POST") {
    const secret = process.env.SOLAR_NETLIFY_SECRET;
    if (!secret) {
      return json({ error: "Server secret is not configured" }, 500);
    }

    const authorization = request.headers.get("authorization") || "";
    if (authorization !== `Bearer ${secret}`) {
      return json({ error: "Unauthorized" }, 401);
    }

    let body;
    try {
      body = await request.json();
    } catch {
      return json({ error: "Invalid JSON" }, 400);
    }

    if (!isValidTelemetry(body)) {
      return json({ error: "Invalid telemetry" }, 400);
    }

    const store = getStore(STORE_NAME);
    await store.set(
      TELEMETRY_KEY,
      JSON.stringify({
        ...body,
        received_at_ms: Date.now(),
      }),
    );

    return json({ accepted: true });
  }

  if (request.method !== "GET") {
    return json({ error: "Method not allowed" }, 405);
  }

  const store = getStore(STORE_NAME);
  const text = await store.get(TELEMETRY_KEY);
  if (!text) {
    return json({
      ldr: [0, 0, 0, 0],
      elevation_position: 500,
      azimuth_position: 500,
      elevation_deg: 90,
      azimuth_deg: 90,
      sample_count: 0,
      online: false,
      age_ms: null,
      test_mode: false,
      uptime_ms: 0,
    });
  }

  const telemetry = typeof text === "string" ? JSON.parse(text) : text;
  const elevation_tenths =
    Math.round((telemetry.elevation_position * 1800) / 1000);
  const azimuth_tenths =
    Math.round((telemetry.azimuth_position * 1800) / 1000);
  const age_ms = Number.isFinite(telemetry.received_at_ms)
    ? Math.max(0, Date.now() - telemetry.received_at_ms)
    : null;

  return json({
    ...telemetry,
    elevation_deg: elevation_tenths / 10,
    azimuth_deg: azimuth_tenths / 10,
    age_ms,
    online: age_ms !== null && age_ms <= MAX_AGE_MS,
    test_mode: telemetry.test_mode === true,
  });
};
