# Market research: where Optum fits

*2026-11-23. Web research with sources; it informs [the gap analysis](../plans/end-goal-gaps.md).*
- **Tags:** items tagged **[search-only]** were seen only in a search summary, not on a fetched page.
  Items marked **unverified** have no source.
- **Coverage:** most vendor "state of" reports are gated, so headlines were visible but not their
  methods.
- **Not a segment study:** no source gives a clean cut for companies of 50–500 people.

## SaaS spend and waste

| Figure | Value | Source |
|---|---|---|
| spend per employee | median **$9,455** | Zylo 2026 SaaS Management Index (40M+ licences, $75B spend; not split by size) |
| spend per employee | $9,200–9,450 a quarter, 2026 | Vertice ($75bn processed; no size split) |
| SMB spend growth (1–500 staff) | +44.1% per employee in 2024 | Zylo 2025, via ChiefMartec |
| apps, mid-market | **116 → 164** in a year (+41%); overall +11%, ending two years of consolidation | BetterCloud 2026 State of SaaS (525 IT and security staff) |
| apps, ≤500 staff | 162 | Zylo 2024 via ChiefMartec, **[search-only, unverified]** |
| licences unused | **36%** | Zylo 2026 |
| licences unused | 53% (2023), 40% (2024) | Productiv (~100M licences); 2024 figure [search-only] |
| overspend without central visibility | at least **25%** through 2028 | Gartner SMP Magic Quadrant 2026, as quoted [search-only] |
| who controls SaaS spend | business units **81%**, IT 15% | Zylo 2026 |
| apps approved by IT | 56% | BetterCloud 2026 |
| SaaS price inflation | 14.3% (Sep 2026), a record 16.4% (Jun 2026) | Vertice [search-only] |

At about $9.4k per employee, a 100-person company spends around $0.9M a year on SaaS. So "a
six-figure bill" is conservative, though the big datasets skew to larger companies.

**Overlap and feature-level waste: no published data found.** The industry measures unused
*licences*, never unused *features* or *overlapping tools*. Optum's measured "1 of the CRM's 14
kinds of record used" has no published equivalent: a differentiator, and a claim Optum must prove
on real companies.

## Who else is here

No one combines the whole loop: measuring, generating owned replacements, proving them by replay,
switching in reversible stages, and finding the next waste.

| Who | What | Recommends or builds | Price | Size | Close to Optum? |
|---|---|---|---|---|---|
| Zylo, Torii, Cledara, Flexera, USU | SaaS management: discovery, licences, renewals | recommend | Cledara £75–500 a month; Torii ~$2.50–2.75 per employee a month [search-only]; Zylo ~$40k a year (aggregator, unverified) | SMB to enterprise | no; Cledara and Torii are the price anchors at the small end |
| Vendr + Vertice, Spendflo | buying and negotiating renewals | recommend and negotiate | ~$18–38k a year [search-only] | mid-market and up | no, but they hold pricing data |
| Celonis, UiPath, Microsoft process mining | process mining | recommend | Microsoft's add-on $5,000 per tenant a month [search-only] | enterprise | no |
| Zapier, Make, n8n, Workato | glue | build glue | Zapier from $19.99 a month; n8n €20–667 | all | what Optum replaces (n8n could be a building block) |
| Retool, Airtable, Softr | tools to build apps | the customer builds | Retool $10–50 per builder a month | all | adjacent |
| Superblocks | "SaaS replacement" on low-code, in the customer's cloud | the customer builds | quote | mid-market and up | medium |
| **Singularity Tech** | a 90-day replacement of one platform, run by them | builds and runs | quote; aims at $500k+ SaaS spend | enterprise | **high in intent** |
| **TTPSC** | audit, prioritise, build AI-native replacements, run both for 30 days | audits and builds | none published | mid to large | **high in intent** |
| managed IT providers | run IT | run | ~$110–185 per user a month [search-only] | 10–500 | the operating model Optum would resemble |
| fractional ops and RevOps | consulting | recommend, sometimes build | $3–15k a month [search-only] | SMB to mid | competes for the same budget |

**The market is consolidating:**
- Vertice agreed to buy Vendr (June 2026).
- Freshworks is buying Torii (October 2026).
- **Productiv shut down in August 2026 with four days' notice, its customers' data deleted** (as
  reported by a competitor, 1Password).

## The business model

- **No vendor publicly sells "our subscription replaces N of yours, for less"** with proven cutover.
  Nearest: Singularity (a written feature-parity guarantee) and TTPSC ("60–80% cheaper", vendor
  marketing, unverified).
- **Demand exists:** Retool's 2026 build-versus-buy report (817 of its own customers, not
  representative) found:
  - 35% have replaced at least one SaaS tool with something built;
  - 78% expect to build more.
  
  The tools most replaced were workflow automations (35%), internal admin tools and BI.
- **Counter-evidence:** Klarna's widely reported exit from Salesforce and Workday was really a move to
  other SaaS (CX Today).
- **Gain-share** (10–20% of savings, by consultancy pages) needs a clean baseline and material spend.
  It stops working once the large savings are captured.
- **Managed IT economics:** best-in-class services gross margin is 48.7% (Service Leadership,
  [search-only]).

## How 50–500-person companies buy

- **Decision:** the CFO or COO signs, IT and security gate it. Buying committees average 5.6 people at
  200–1,000 staff [search-only].
- **Triggers:**
  - price inflation;
  - unexpected consumption and AI charges (78% of IT leaders hit them, Zylo 2026);
  - renewals;
  - mergers.
- **Review depth by deal size** (Vertice, Q3 2026):

  | Deal size | Days | Review |
  |---|---|---|
  | under $10k | ~56 | often one department |
  | $10–50k | ~70 | finance and security join |
  | $50–100k | ~78 | deeper security and legal |
  | over $100k | ~91 | CEO or CFO sign-off and a full risk assessment |

- **Security expectations:** SOC 2 Type II is increasingly expected, and Type I bridges the gap
  (compliance vendors; [search-only]). SOC 2 costs ~$25–60k in the first year. Segment-specific
  demands are unverified.

## What being the maintainer means

- **GDPR:**
  - Optum is a **processor** (Art. 28): a written contract, instructions, security, help with data
    subject rights, audits, approved sub-processors.
  - Deletion or return of data at the end.
  - **Recorded replay days are personal data**, so the DPA must cover them.
- **EU Data Act:** switching rules for data processing services apply since 2025-09-12, and switching
  charges are banned from 2027-01-12. If Optum hosts for EU customers, exit and portability must be
  built in.
- **EU Cyber Resilience Act:** reporting of exploited vulnerabilities since 2026-09-11, main duties
  from 2027-12-11. Whether a hosted Optum service or the code it hands over is in scope needs legal
  review.
- **Insurance:** tech E&O typically $1M per claim for small firms, with cyber separate. A contractual
  liability cap is needed.
- **SLAs:** 99.9% monthly is the common commitment, with credits as the sole remedy. Running many
  systems for one customer concentrates their risk on Optum.
- **Generated code:** studies (vendor-authored, [search-only]) find about one in three AI-generated
  snippets has a security flaw, and twice the security violations of human code.
- **Lock-in answers in the market:** data portability, open source, source-code escrow, and
  customer-owned infrastructure.

## Industries

- **No industry ranking of fragmentation was found.**
- **Okta 2025:** manufacturing's adoption is flat or shrinking, which cuts against the "light
  manufacturing" guess.
- **Zapier's ~20M live workflows:** spreadsheets are the most common app in them.
- **Choose the segment from pilots,** not from this.

## Not found

- the waste share and overlap counts for SMBs;
- fragmentation by industry;
- usual liability caps;
- what 50–500-person buyers demand in security reviews;
- any customer case of a replace-with-subscription deal landing below the old cost;
- Make's and Softr's prices;
- managed IT net margins.
