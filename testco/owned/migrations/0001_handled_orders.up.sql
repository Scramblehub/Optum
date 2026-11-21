-- What the orders service has done: one row per order it handled (paid, invoiced, completed).
create table handled_orders (
  order_id    text primary key,
  charge      text not null,
  invoice     integer,
  total       numeric(12, 2),
  handled_at  timestamptz not null default now()
);
