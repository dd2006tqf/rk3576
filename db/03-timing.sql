PRAGMA foreign_keys=ON;
BEGIN IMMEDIATE;
-- 一次接件对应一个周期。只有真正建单后才有关联的检测编号。
CREATE TABLE cycle_timings (
  run_id TEXT NOT NULL,
  cycle INTEGER NOT NULL CHECK(cycle>0),
  started_ms INTEGER NOT NULL,
  recipe_version TEXT NOT NULL,
  inspection_id TEXT UNIQUE REFERENCES inspections(inspection_id),
  di_us INTEGER CHECK(di_us>=0),
  lock_us INTEGER CHECK(lock_us>=0 AND lock_us>=di_us),
  commit_us INTEGER CHECK(lock_us IS NOT NULL AND commit_us>=lock_us OR commit_us IS NULL),
  ro_readback_us INTEGER CHECK(commit_us IS NOT NULL AND ro_readback_us>=commit_us OR ro_readback_us IS NULL),
  ui_us INTEGER CHECK(commit_us IS NOT NULL AND ui_us>=commit_us OR ui_us IS NULL),
  lux REAL CHECK(lux>=0),
  lux_age_ms INTEGER CHECK(lux_age_ms>=0),
  output_valid INTEGER CHECK(output_valid IN (0,1)),
  reason TEXT,
  video_ref TEXT,
  PRIMARY KEY(run_id,cycle)
);
CREATE INDEX cycles_by_time ON cycle_timings(started_ms,run_id,cycle);
PRAGMA user_version=3;
COMMIT;
