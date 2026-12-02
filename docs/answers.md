# The company answers file, and where a process leaves the software

Optum learns from what it observes: code, traffic and the tools' own descriptions. Some things only
the company can say: what people do between two systems, what happens each March, why a rule exists.
The answers file is where those go, as **declared** evidence, kept apart from what's observed and
never mistaken for it.

```sh
optum answers company-answers.json                                  # check it
optum bridges --recordings recordings/ --answers company-answers.json   # offline steps, found and declared
```

## The file

```json
{"answers_version": "0.1",
 "interviews": [{"id": "i1", "who": "QC lead", "when": "2026-11-20",
                 "answers": [{"q": "What happens between a CAD release and inspection?",
                              "a": "The shop floor fabricates it; QC gets the part number on the traveller.",
                              "topics": ["offline", "fabrication"]}]}],
 "facts": [{"id": "f1", "kind": "seasonal", "fact": "volume doubles in March", "source": "i1"}],
 "workflow_edits": [{"id": "o1", "op": "bridge", "name": "fabrication",
                     "from": {"system": "cad", "resource": "releases"},
                     "to": {"system": "qc", "resource": "inspections"},
                     "key": {"from": "part_number", "to": "part_number"},
                     "typical": "about 2 days", "source": "i1",
                     "marked_by": "Optum engineer", "status": "confirmed"}]}
```

- **Interviews:**
  - `who` is a role ("QC lead"), not a name. An email there is warned about.
  - Answers stay in the company's environment, like everything else.
- **Facts:** seasonal work, volumes, policies, anything Optum can't observe in the window. Each names
  its source.
- **Workflow edits:** how the Workshop should see the workflows, where the recordings alone get it
  wrong. Each is `proposed` until a person makes it `confirmed`, and only a confirmed edit is applied:

  | Op | Fields | When |
  |---|---|---|
  | **bridge** | `from`, `to`, `key`, `typical` | one process, with a step off the software between (fabrication between CAD and QC) |
  | **join** | `from`, `to`, `key` | one process, linked in software by a key Optum didn't pick up |
  | **divide** | `workflow`, `by` (`{"field": F}` or `{"actor": true}`), `parts` (`[{name, values}]`) | two processes recorded as one (wholesale and web orders, told apart by a field or by who does them) |
  | **merge** | `workflows` (two or more), `name` | one process done in several places (phone orders in the CRM, web orders in the shop) |

- **Every fact and edit names its source:** an interview's id, or `document: <what>`. The check
  refuses:
  - anything without a source, or with an unknown one;
  - a duplicate id;
  - an edit missing its fields;
  - a value that falls in two parts of a divide.

## Where a process leaves the software

A fab shop goes from CAD to fabrication to quality control. The recordings show two workflows: parts
released in CAD, and inspections created in QC. Fabrication happens on the floor, with no system
involved, so nothing in the traffic says the two are one process. Optum would treat them as two.

**`optum bridges` finds candidates:** records of one resource joined to records created later in
another system by a field with the same value. The rules:
- **One to one:** a value held by two releases, or two inspections, joins nothing.
- **Always later:** the later record is created after the earlier one's last write.
- **Key-like values only:** ids and codes, not statuses, dates, emails or small numbers.
- **At least 3 pairs** (`--min-pairs`).
- **A median gap over a minute.** Closer than that, software already joins them: an automation, not
  an offline step. The test company has only those, and none is proposed.

Each candidate reports the pairs, the share of the later records it joins, and the gap: median,
shortest and longest. The gap is the offline step's own time: how long fabrication takes, which no
system records.

**A candidate is a proposal, never a join.** A person confirms it as a `bridge` edit in the answers
file, with its source.

**Every edit is checked against the recordings** by `optum bridges --answers`, with what it would
change, and a warning when the evidence fits another op better:
- **bridge or join:** the cases it joins, and the gap. A "bridge" under a minute is software, so it's
  a join; a "join" over an hour has something off the software in between, so it's a bridge.
- **divide:** the records in each part, and how many fall in none.
- **merge:** each workflow's records. One with none in the window is flagged, in case its system or
  resource is wrong. On the made-up fab shop in the tests, 5 of 6 inspections join
their releases by part number, and fabrication takes 2 days (median, 40 to 56 hours).

## Where the edits come from: the set-up stage, and the Workshop's MCP tools

Both produce the same edits in the same file. They're applied by one deterministic implementation, so
there's one place to check and test them:

- **Set-up and pre-process (engagement steps 0 to 2):**
  - the interviews are processed into the answers file's JSON: questions, answers and topics;
  - people add **markers** by hand on that JSON: an edit with `source` pointing at the answer that
    justifies it, and `marked_by` with their role;
  - `optum answers` checks the file, and `optum bridges --answers` shows each edit's effect on the
    recordings before anyone confirms it.
- **The Workshop's MCP tools** (`optum mcp setup --answers F --recordings R --audit A --as ROLE`, an
  MCP server on stdio): `bridge`, `join`, `divide`, `merge`, and `preview`. Each call goes in the
  audit chain. Each tool:
  - writes a *proposed* edit, citing the answer it comes from;
  - returns the same evidence and warnings;
  - leaves confirming to a person.
  
  These tools belong to the Workshop's set-up session, **before generation**, because an edit changes
  what gets generated. In the polish session after the gate, nothing goes back to the generator
  ([polish-layer.md](plans/polish-layer.md)). An edit found there becomes a finding for a second round,
  or a feature service.

## Next

- **Done (2026-12-02): `optum model --answers FILE` applies the confirmed edits.** The model gains a
  `processes` section: each kind of case is a process until a confirmed edit says otherwise.
  - a bridge joins two workflows into one process, with the offline time as a step of its own (the
    typical time declared, and the gap measured);
  - a join links them without one;
  - a divide makes one process per part, each derived from its own cases (its own path, its own
    actors); a merge makes one of several, with the cases in each place;
  - a proposed edit isn't applied, nor one taking a workflow another edit already took: each is
    listed with the reason;
  - facts appear as declared, beside what's observed.

  Still open: `optum plan` targets a process rather than a kind of case.
- **Optum Suite** shows the joined process in Flows, the offline step drawn as off the software.
- **Seasonal facts** feed the plans' questions on what never ran in the window.
