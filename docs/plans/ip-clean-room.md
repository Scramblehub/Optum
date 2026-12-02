# Plan: building replacements without copying anyone's product

*Draft of 2026-11-22. How Optum Workshop rebuilds the part of a SaaS a customer uses without taking
what the vendor owns. This is an engineering policy, not legal advice. Before the first real
engagement, IP counsel reviews it and the per-engagement checklist, in each country Optum works in.*

## The idea, and where it's sound

Optum measures how much of each tool a company uses (accounting: 3 of the 280 kinds of record it
offers, on the test company). It rebuilds that part, simplified, around the company's own workflows,
then retires the tool. Rebuilding *what a tool does* for a customer is generally lawful. Copying
*how the vendor expressed it* is not. The process is built so that only the first can happen.

## What's protected, and by what

The law varies by country; this is the general shape, for counsel to confirm.

| Protection | What it covers | What it means for Optum |
|---|---|---|
| **Copyright** | expression: source and object code, UI text and graphics, documentation, possibly a distinctive screen design | never copy any of it. Ideas, methods, functionality and algorithms as such aren't covered by copyright (US 17 U.S.C. §102(b); in the EU, the Software Directive art. 1(2)) |
| **Contract** (terms of service, licence) | whatever the customer agreed to: often no reverse engineering, no automated access or scraping, no benchmarking, no building a competing product | **the main risk with SaaS.** The customer is the party bound. Optum must not lead them into a breach, and could be liable for inducing one. Each tool's terms are read before observing it |
| **Patents** | specific inventions, including some software methods | working independently, or in a clean room, is **no defence** against a patent. An algorithmic feature gets a freedom-to-operate check by counsel before it's built |
| **Trade secrets** | an algorithm kept hidden | reverse engineering a product obtained lawfully is generally a proper means (US DTSA; EU Trade Secrets Directive art. 3), **unless a contract forbids it**, and SaaS terms often do |
| **Anti-circumvention** (US DMCA §1201, EU equivalents) | bypassing technical protection: encryption, obfuscation, licence checks | never bypass any of it, whatever the purpose |
| **Database rights** (EU) | a vendor's own compiled data | export the customer's data; never the vendor's datasets |
| **Trademarks, trade dress** | names, logos, a recognisable look | the replacement has its own names (the polish session's job) and its own look (the developers') |

**On the example of a customer insight tool with a hidden algorithm.** There's usually no code to
reverse engineer: a SaaS runs its algorithm on the vendor's servers. "Reverse engineering" it means
sending it inputs and studying the outputs, which is what many terms of service forbid explicitly
(automated queries, model extraction, competitive analysis). Where the terms forbid it, doing it is
a breach of contract, however legal the technique. And if the method is patented, rebuilding it is
infringement however it was learned. So the answer isn't "reverse engineer the algorithm": it's
"rebuild what the customer needs from it" (below), which is usually much less.

## The process: the spec is the wall

A clean room: what's observed on one side never reaches the builders except as a description of
behaviour.

1. **Before observing (engagement step 0): read the terms.**
   - For each in-scope tool, the terms are read for: observing its traffic, exporting the customer's
     data, automated access, reverse engineering, benchmarking, and building a substitute.
   - The customer's counsel signs off on the list.
   - It's recorded in the deployment file as `terms` per system: `observe`, `export`, `probe`, each
     allowed, forbidden or unclear. "Unclear" is treated as forbidden.
   - Optum refuses to record or probe a system whose terms forbid it. The access plan carries the same
     limits.
2. **Observe only normal use.** What Optum learns comes from:
   - the customer's own use: their traffic and their exports;
   - the vendor's published descriptions: OpenAPI files and documentation for the *interface*, read,
     never copied.
   
   No probing campaigns where the terms forbid them, and no circumvention ever. Binary analysis runs
   only on code the customer owns, or is licensed to analyse.
3. **What crosses: the behaviour spec, and nothing else.**
   - **Allowed:** operations, fields, the customer's records and lifecycles, the customer's rules, and
     how often each is used.
   - **Never:** vendor code, UI text, help text, screens, error messages or assets.
   - **Who sees what:** generation, the polish model and the Suite's model see the spec and the
     customer's own materials, never vendor materials.
   
   This is already how Optum works: `optum infer` learns from traffic, the plans cite their evidence,
   and `optum generate` builds from the plan and Optum's own function store.
4. **Build what the customer needs, not the vendor's product.**
   - The usage share decides the slice: the 3 of 280 kinds of record, not the 280.
   - For each part, the question is "what does this company need done", answered from its workflows
     and interviews. It is never "what does the vendor's version do internally".
5. **Algorithmic features are rebuilt from the customer's goals, not the vendor's method.** A score, a
   segment, a forecast:
   - built from the customer's own data, with the customer's stated rules, using published, standard
     methods (with the references cited in the plan);
   - validated against the outcomes the customer cares about (did the flagged customers leave?);
   - compared with the vendor's outputs on the customer's own records **only where the terms allow
     it**, and as a check, never as the target to reproduce;
   - checked by counsel for patents before it's built.
   
   Often the simpler version is the point: the customer used one score out of a suite of models.
6. **Interoperability, not imitation.** Where a tool stays, Optum calls it through adapters, using its
   published interface. The replacement offers its own interface, not a clone of the vendor's API.
7. **Provenance, for every generated piece.** Each service records where every part came from:
   - the plan step and its evidence;
   - the function store entry and its origin: in-house, or open source with its licence;
   - the polish changes and who approved them.
   
   That's the proof of independent creation if it's ever questioned. The function store tracks the
   licence of anything open source, and nothing with a licence that conflicts with the customer's use
   goes in.

## What to build

| Piece | Notes |
|---|---|
| `terms` per system in the deployment file, enforced | the recorder and any probe refuse a system whose terms forbid it; the access plan carries the limits |
| a terms checklist for step 0 | the questions above, per tool, for the customer's counsel |
| `optum provenance` | per service: each part's plan step, evidence, function store origin and licence, and polish changes |
| licences in the function store | every entry's origin and licence, checked against the customer's use |
| a guard on what crosses the wall | the plan and spec formats hold no free text copied from a vendor (UI strings, docs); flagged if seen |
| counsel's review | of this plan and the checklist, before the first engagement; patent checks per algorithmic feature |

Built (2026-12-02):
- **Terms, enforced:** `terms` per system in the deployment; `optum terms` lists them (exit 1 while one
  is missing); `optum infer --deployment`, `optum model` and `optum plan` withhold the recordings of a
  system whose `observe` isn't `allowed`, and the model says which. Still open: the recorder and the
  probe tools reading `probe` themselves.
- **The checklist:** [docs/terms-checklist.md](../terms-checklist.md).
- **`optum provenance SERVICE_DIR`:** each plan step with its evidence and its line in the code; the
  store entries copied in, with origin and licence (copyleft, missing or not on the customer's list is
  a finding); the approval; polish changes; and free text in the plan or answers that may be a
  vendor's (markup, prose), flagged. With `--audit LOG` (also on `optum gate`), the chain is verified
  and the service generated again from its plan, answers and the log's approvals, then compared file
  by file: a difference the polish log doesn't name is a finding, and so are approvers in the code's
  header that aren't the log's. Without it, the code is matched only by its header and step markers,
  and the report says so. Exits 1 on any finding.

## Decisions for you

- **Engaging counsel:** an IP lawyer to review this before the first real customer (recommended), and
  who pays for freedom-to-operate checks on algorithmic features: Optum or the customer.
- **Unclear terms:** treated as forbidden (recommended). The alternative is asking the vendor, through
  the customer.
