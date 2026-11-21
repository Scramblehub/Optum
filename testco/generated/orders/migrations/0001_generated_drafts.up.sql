-- Writes a shadow run would have made, for comparison with the system it shadows.
create table generated_drafts (
  id bigserial primary key,
  case_id text not null,
  step integer not null,
  operation text not null,
  payload jsonb not null,
  at timestamptz not null default now()
);
