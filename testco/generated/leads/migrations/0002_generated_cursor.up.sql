-- How far polling has got: the last case done, so the next poll asks only for newer ones.
create table generated_cursor (
  name text primary key,
  value text not null
);
