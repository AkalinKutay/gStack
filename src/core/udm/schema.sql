-- Subscriber database (core-network.md 5). The store sets journal_mode = WAL, synchronous = FULL
-- and foreign_keys = ON on every connection; without the last one the REFERENCES have no effect.
-- A migration sets foreign_keys = OFF before BEGIN, because DROP TABLE would delete the rows of the
-- child tables, and runs foreign_key_check before COMMIT.
-- *_enc: nonce (12 octets) || AES-256-GCM ciphertext || tag (16 octets).

CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL) STRICT;
INSERT INTO meta VALUES('schema_version', '1');                                -- of this file

CREATE TABLE home_key(                                                         -- SUCI keys of the home network
  key_id INTEGER PRIMARY KEY CHECK(key_id BETWEEN 1 AND 255),
  scheme INTEGER NOT NULL CHECK(scheme IN (1, 2)),                             -- 1: profile A, 2: profile B
  priv_enc BLOB NOT NULL, pub BLOB NOT NULL) STRICT;

CREATE TABLE subscriber(
  supi TEXT PRIMARY KEY CHECK(length(supi) BETWEEN 6 AND 15 AND supi NOT GLOB '*[^0-9]*'),
  algorithm TEXT NOT NULL CHECK(algorithm IN ('milenage', 'tuak')),
  k_enc BLOB NOT NULL, opc_enc BLOB NOT NULL,
  tuak_iterations INTEGER NOT NULL DEFAULT 1 CHECK(tuak_iterations BETWEEN 1 AND 255),
  res_len INTEGER NOT NULL DEFAULT 8,                                          -- octets
  amf_field INTEGER NOT NULL DEFAULT 0x8000 CHECK(amf_field BETWEEN 0x8000 AND 0xFFFF),  -- separation bit 1
  sqn INTEGER NOT NULL DEFAULT 0 CHECK(sqn BETWEEN 0 AND 0xFFFFFFFFFFFF),
  ue_ambr_dl INTEGER NOT NULL CHECK(ue_ambr_dl BETWEEN 1000 AND 4000000000000),  -- bit/s
  ue_ambr_ul INTEGER NOT NULL CHECK(ue_ambr_ul BETWEEN 1000 AND 4000000000000),
  blocked INTEGER NOT NULL DEFAULT 0 CHECK(blocked IN (0, 1)),
  CHECK((algorithm = 'milenage' AND res_len = 8 AND tuak_iterations = 1)
     OR (algorithm = 'tuak' AND res_len IN (4, 8, 16)))) STRICT;

CREATE TABLE nssai(
  supi TEXT NOT NULL REFERENCES subscriber ON DELETE CASCADE,
  sst INTEGER NOT NULL CHECK(sst BETWEEN 0 AND 255),
  sd INTEGER NOT NULL DEFAULT 0xFFFFFF CHECK(sd BETWEEN 0 AND 0xFFFFFF),       -- 0xFFFFFF: no SD; NULLs are all distinct
  is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)),
  PRIMARY KEY(supi, sst, sd)) STRICT;

CREATE TABLE session(
  supi TEXT NOT NULL, sst INTEGER NOT NULL, sd INTEGER NOT NULL DEFAULT 0xFFFFFF,
  dnn TEXT NOT NULL COLLATE NOCASE,
  pdu_type INTEGER NOT NULL CHECK(pdu_type = 1),                               -- 1: IPv4
  ambr_dl INTEGER NOT NULL CHECK(ambr_dl BETWEEN 1000 AND 4000000000000),      -- bit/s
  ambr_ul INTEGER NOT NULL CHECK(ambr_ul BETWEEN 1000 AND 4000000000000),
  five_qi INTEGER NOT NULL DEFAULT 9 CHECK(five_qi IN (5, 6, 7, 8, 9, 10, 69, 70, 79, 80)),  -- non-GBR
  arp INTEGER NOT NULL DEFAULT 8 CHECK(arp BETWEEN 1 AND 15),
  arp_can_preempt INTEGER NOT NULL DEFAULT 0 CHECK(arp_can_preempt IN (0, 1)),
  arp_preemptable INTEGER NOT NULL DEFAULT 0 CHECK(arp_preemptable IN (0, 1)),
  up_integrity INTEGER CHECK(up_integrity BETWEEN 0 AND 2),                    -- 0 required, 1 preferred, 2 not needed
  up_ciphering INTEGER CHECK(up_ciphering BETWEEN 0 AND 2),                    -- NULL: (DNN, S-NSSAI) configuration
  static_ipv4 INTEGER CHECK(static_ipv4 BETWEEN 1 AND 0xFFFFFFFE),             -- 32 bits, host byte order
  is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)),
  PRIMARY KEY(supi, sst, sd, dnn),
  FOREIGN KEY(supi, sst, sd) REFERENCES nssai ON DELETE CASCADE) STRICT;
CREATE UNIQUE INDEX session_default ON session(supi, sst, sd) WHERE is_default = 1;
CREATE UNIQUE INDEX session_ipv4 ON session(static_ipv4) WHERE static_ipv4 IS NOT NULL;

CREATE TABLE ims_identity(
  supi TEXT PRIMARY KEY REFERENCES subscriber ON DELETE CASCADE,
  impi TEXT NOT NULL UNIQUE, home_domain TEXT NOT NULL,
  auth_app TEXT NOT NULL CHECK(auth_app IN ('usim', 'isim')),
  isim_k_enc BLOB, isim_opc_enc BLOB,
  isim_sqn INTEGER NOT NULL DEFAULT 0 CHECK(isim_sqn BETWEEN 0 AND 0xFFFFFFFFFFFF),
  CHECK(auth_app = 'usim' OR (isim_k_enc IS NOT NULL AND isim_opc_enc IS NOT NULL))) STRICT;

CREATE TABLE ims_public_identity(
  impu TEXT PRIMARY KEY,
  supi TEXT NOT NULL REFERENCES ims_identity ON DELETE CASCADE,
  is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)),
  barred INTEGER NOT NULL DEFAULT 0 CHECK(barred IN (0, 1)),
  CHECK(is_default = 0 OR barred = 0)) STRICT;                                 -- the default IMPU is never barred
CREATE UNIQUE INDEX ims_default_impu ON ims_public_identity(supi) WHERE is_default = 1;
