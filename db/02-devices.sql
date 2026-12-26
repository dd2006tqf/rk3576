PRAGMA foreign_keys=ON;
BEGIN IMMEDIATE;
CREATE TABLE device_snapshots (
  inspection_id TEXT PRIMARY KEY NOT NULL REFERENCES inspections(inspection_id),
  profile TEXT NOT NULL CHECK(profile IN ('vision','industrial')),
  io_session TEXT, di_sample_ms INTEGER, di_age_ms INTEGER CHECK(di_age_ms>=0),
  di_mask INTEGER, ro_mask INTEGER,
  lux REAL CHECK(lux>=0), lux_sample_ms INTEGER, lux_age_ms INTEGER CHECK(lux_age_ms>=0),
  lux_status TEXT NOT NULL, trigger_kind TEXT NOT NULL,
  CHECK(lux IS NULL OR (lux_sample_ms IS NOT NULL AND lux_age_ms IS NOT NULL))
);
CREATE TABLE device_events (
  event_id INTEGER PRIMARY KEY,
  utc_ms INTEGER NOT NULL, device TEXT NOT NULL, event_code TEXT NOT NULL,
  session_id TEXT NOT NULL, inspection_id TEXT REFERENCES inspections(inspection_id),
  details_json TEXT NOT NULL DEFAULT '{}'
);
CREATE INDEX device_timeline ON device_events(device,utc_ms);
CREATE INDEX event_by_inspection ON device_events(inspection_id,event_id);
PRAGMA user_version=2;
COMMIT;
