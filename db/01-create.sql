PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
PRAGMA foreign_keys=ON;
PRAGMA busy_timeout=3000;
BEGIN IMMEDIATE;
CREATE TABLE inspections (
  inspection_id TEXT PRIMARY KEY NOT NULL,
  part_id TEXT,
  session_id TEXT NOT NULL,
  frame_id INTEGER NOT NULL,
  captured_ms INTEGER NOT NULL,
  finished_ms INTEGER,
  recipe_version TEXT NOT NULL,
  recipe_json TEXT NOT NULL,
  model_hash TEXT NOT NULL,
  algorithm TEXT NOT NULL CHECK(algorithm IN ('rules','bank','fusion')),
  evidence_json TEXT NOT NULL DEFAULT '{}',
  threshold REAL,
  score REAL,
  result TEXT NOT NULL DEFAULT 'PENDING'
    CHECK(result IN ('PENDING','OK','NG','REVIEW','ERROR')),
  reason TEXT NOT NULL DEFAULT '',
  image_state TEXT NOT NULL DEFAULT 'WRITING'
    CHECK(image_state IN ('WRITING','READY','MISSING','PURGING','PURGED')),
  has_overlay INTEGER NOT NULL DEFAULT 0 CHECK(has_overlay IN (0,1)),
  CHECK((result='PENDING') = (finished_ms IS NULL)),
  CHECK(result NOT IN ('OK','NG') OR algorithm='rules'
        OR (score IS NOT NULL AND threshold IS NOT NULL)),
  CHECK(result NOT IN ('OK','NG') OR algorithm='bank'
        OR length(trim(evidence_json))>2),
  CHECK(result NOT IN ('ERROR','REVIEW') OR length(trim(reason))>0),
  CHECK((result='PENDING') = (image_state='WRITING')),
  UNIQUE(session_id,frame_id)
);
CREATE UNIQUE INDEX one_pending ON inspections(result) WHERE result='PENDING';
CREATE INDEX by_capture ON inspections(captured_ms DESC);
CREATE INDEX by_part ON inspections(part_id,captured_ms DESC);
CREATE TABLE reviews (
  review_id INTEGER PRIMARY KEY,
  inspection_id TEXT NOT NULL REFERENCES inspections(inspection_id),
  reviewed_ms INTEGER NOT NULL,
  reviewer TEXT NOT NULL CHECK(length(trim(reviewer))>0),
  decision TEXT NOT NULL CHECK(decision IN ('OK','NG','REVIEW')),
  reason TEXT NOT NULL CHECK(length(trim(reason))>0)
);
CREATE INDEX review_history ON reviews(inspection_id,review_id DESC);
CREATE TRIGGER freeze_result
BEFORE UPDATE OF result,score,threshold,recipe_json,recipe_version,model_hash,
  algorithm,evidence_json,
  reason,finished_ms,captured_ms,frame_id,session_id,part_id,inspection_id ON inspections
WHEN OLD.result<>'PENDING'
BEGIN
  SELECT RAISE(ABORT,'final inspection is immutable');
END;
CREATE TRIGGER review_final_only BEFORE INSERT ON reviews
WHEN EXISTS (SELECT 1 FROM inspections
             WHERE inspection_id=NEW.inspection_id AND result='PENDING')
BEGIN
  SELECT RAISE(ABORT,'inspection not finished');
END;
CREATE TRIGGER keep_reviews_update BEFORE UPDATE ON reviews
BEGIN
  SELECT RAISE(ABORT,'append reviews only');
END;
CREATE TRIGGER keep_reviews_delete BEFORE DELETE ON reviews
BEGIN
  SELECT RAISE(ABORT,'append reviews only');
END;
PRAGMA user_version=1;
COMMIT;
