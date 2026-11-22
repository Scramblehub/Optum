-- The owned lists service (stage 2): the form's responses, the leads they made, and the VIP list
-- with staff notes. One row per person in leads and vips, keyed by their normalised email (identity).
create table responses (
  submission_id    text primary key,           -- the form's own id for one submission, or legacy:<id>
  email            text not null,
  first_name       text,
  last_name        text,
  how_did_you_hear text,
  received_at      timestamptz not null default now(),
  origin           text not null,              -- form (sent to this service) or imported (from the forms tool)
  legacy_id        text                        -- the forms tool's row id, for imported responses
);
create table leads (
  email        text primary key,
  first_name   text,
  last_name    text,
  source       text,
  submission   text not null references responses (submission_id),
  crm_contact  text,                           -- the CRM contact this person is (found or created)
  created_at   timestamptz not null default now()
);
create table vips (
  email       text primary key,
  first_name  text,
  last_name   text,
  orders      integer not null default 0,
  notes       text,
  legacy_row  text,                            -- the spreadsheet's row id, for rows imported from it
  updated_at  timestamptz not null default now()
);
