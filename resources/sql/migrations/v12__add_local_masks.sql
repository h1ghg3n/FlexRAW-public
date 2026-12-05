ALTER TABLE develop_params ADD COLUMN local_masks_json TEXT NOT NULL
    DEFAULT '{"version":1,"sourceBasis":null,"masks":[]}';

UPDATE schema_version SET version = 12;
