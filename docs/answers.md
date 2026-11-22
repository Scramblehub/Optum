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
 "offline_steps": [{"id": "o1", "name": "fabrication",
                    "from": {"system": "cad", "resource": "releases"},
                    "to": {"system": "qc", "resource": "inspections"},
                    "key": {"from": "part_number", "to": "part_number"},
                    "typical": "about 2 days", "source": "i1"}]}
```

- **Interviews:**
  - `who` is a role ("QC lead"), not a name. An email there is warned about.
  - Answers stay in the company's environment, like everything else.
- **Facts:** seasonal work, volumes, policies, anything Optum can't observe in the window. Each names
  its source.
- **Offline steps:** a part of a process that happens off the software. Each names:
  - the resource it starts after, and the resource created after it;
  - the field carrying the same value on both sides (the key);
  - its source.
- **Every fact and step names its source:** an interview's id, or `document: <what>`. The check
  refuses anything without one, an unknown source, a duplicate id, or a step without its key.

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

**A candidate is a proposal, never a join.** A person confirms it by declaring it in the answers
file, with its source. A declared step is checked against the recordings: "seen", with the cases it
joins, or "not seen in this window". On the made-up fab shop in the tests, 5 of 6 inspections join
their releases by part number, and fabrication takes 2 days (median, 40 to 56 hours).

## Next

- **The model reads the answers file:**
  - a declared offline step joins its two workflows into one process, with the offline time as a step
    of its own (how long fabrication takes is often where the time goes);
  - facts appear in the evidence as declared, beside what's observed.
- **Optum Suite** shows the joined process in Flows, the offline step drawn as off the software.
- **Seasonal facts** feed the plans' questions on what never ran in the window.
