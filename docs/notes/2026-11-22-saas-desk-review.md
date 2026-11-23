# SaaS desk review: what Optum can see, and how well it can live with a kept tool

*2026-11-22. A desk review of 15 popular SaaS tools, written from background knowledge, without
fetching vendor pages. **Every specific here (limits, plan tiers, retention, terms wording) is
unverified** and is a hypothesis for the [SaaS plateau loop](../plans/saas-plateau.md) to check, not
a fact to quote. Not legal advice.*

## Where Optum goes blind

1. **Logic inside the tool:** Salesforce Flows and Apex, HubSpot workflows, Zendesk triggers, Jira
   automation, Shopify Flow and Functions, Power Automate. These change records with no call from the
   company. In traffic they appear only as a write by a system or integration user.
2. **Scripts and formulas:** Apex, SuiteScript, Apps Script, ServiceNow business rules,
   FeatureScript. Deterministic code, readable statically if exported.
3. **Scheduled jobs and bulk imports:** sparse writes at odd times, and per-row meaning hidden in one
   bulk file.
4. **AI features** (Einstein, Breeze, Now Assist, Gemini, Copilot): observe inputs and outputs only,
   and mark them "needs a human decision".
5. **Configuration as behaviour:** picklists, validation rules, permission sets, price tables. Needs
   the metadata, not traffic.
6. **Vendor-managed logic:** managed packages, marketplace apps, fraud scoring, tax engines. Replace
   with the customer's own rules; never learn the vendor's.
7. **Vendor-to-vendor paths:** Stripe → QuickBooks, Shopify → Xero apps. Only the audit logs on each
   end show them.
8. **Native or certificate-pinned clients** (Teams, Slack, CAD): only the saves are visible.
9. **Rare paths** (year-end, refunds): absent from a short window. Need a long capture or an
   audit-log backfill.
10. **Shared integration users:** hide which process wrote what.

**Exportable definitions Optum could read:**
- Salesforce: Flow XML, Apex, validation rules;
- Power Platform: solutions and flow JSON;
- NetSuite: SDF XML and SuiteScript;
- ServiceNow: update sets;
- Google: Apps Script;
- Make: blueprints;
- Zendesk, HubSpot and Jira: rule JSON;
- Shopify: Liquid themes;
- Onshape: FeatureScript.

Little or nothing exports from Zapier, Slack Workflow Builder, Mailchimp journeys, Stripe's dashboard
settings, managed packages, or AI features.

## Insertion points

| Point | Catches | Misses |
|---|---|---|
| egress proxy with TLS inspection | company code's API calls; browser use | pinned desktop apps, QUIC (HTTP/3) unless blocked, gRPC and WebSockets without support, vendor-to-vendor traffic, off-VPN staff; endpoints Microsoft and Google advise not to intercept |
| API gateway | the company's own integrations, cleanly | anything that bypasses it |
| audit logs and event APIs | what the tool did by itself, by any path | detail is thin; plan-gated; 30–180 days retention; lag |
| change data capture and webhooks | field-level changes, automations' included | *why* (which rule); event allocations |
| SSO and SCIM logs | which apps are used, by whom | anything inside an app |
| exported definitions | the configured logic itself | runtime data; compiled or managed packages |

What's *called* comes from the proxy; what the tool *does by itself* comes from audit logs, change
feeds and exported definitions. Optum needs all three.

## Integration-ability when a tool is kept (grade A to D)

| Tool | Grade | Why |
|---|---|---|
| Stripe | A | idempotency keys, signed and retried webhooks, events API, dated API versions, free test mode |
| Salesforce | B+ | rich API and change data capture with replay, sandboxes, long version support; API limits per org, automations fire on API writes, add-ons for events |
| Shopify | B+ | GraphQL, bulk operations, dated versions (~12 months); cost-based throttling, unordered webhooks |
| Microsoft 365 / Dynamics | B | delta queries, change notifications; many surfaces, subscriptions to renew, retirements |
| Google Workspace | B | change feeds and sync tokens; restricted scopes need a security assessment |
| Zendesk | B | incremental exports, signed webhooks; triggers fire on API writes |
| DocuSign | B | Connect webhooks with retries, audit trail, developer sandbox |
| ServiceNow | B- | the table API reaches everything; business rules fire on writes; customer-defined schemas |
| HubSpot | B- | good CRM API; workflows fire on writes; search is eventually consistent; burst limits |
| Jira / Atlassian | B- | decent REST and webhooks; platform migration (Connect to Forge) in progress |
| NetSuite | C+ | broad API but tight concurrency, SOAP being retired, no native webhooks |
| QuickBooks Online | C+ | change feed and webhooks, but narrow, 500 requests a minute, refresh tokens tied to a person |
| Xero | C+ | 5,000 calls a day, 30-minute tokens, tenant caps |
| Slack | C+ | stable events, but rate limits cut for non-marketplace apps; exports plan-gated |
| Zapier / Make | C | no durable contract for history, retries or export: better replaced than kept |
| Autodesk / Onshape | C | renames and moves (Forge to APS); proprietary formats; design intent not portable |

## What every adapter for a kept tool must do

- **Webhooks as hints:** dedupe by event id, and treat a scheduled "changed since" pass as the
  source of truth. Webhooks everywhere are delivered at least once and unordered, and most can't be
  replayed.
- **Idempotent writes:** Stripe's idempotency keys, or an external-id upsert or request id
  elsewhere.
- **Back off under limits:** honour Retry-After, cost points and concurrency headers.
- **A dedicated integration identity per vendor, never a person,** with its token lifecycle managed.
  QuickBooks and Xero tokens break when the authorising person leaves.
- **Echo suppression and automation bypass,** so a write by the owned service doesn't trigger the
  vendor's own automation a second time. This is the double-processing risk; the list of automations
  that fire on API writes is its register.
- **Compensation (sagas) across objects.** No vendor offers atomicity across objects outside itself.
- **Pinned API versions and contract monitors:** a weekly schema check against the sandbox,
  deprecation headers, and vendor changelogs. Shopify silently falls back if a version expires.
- **Replay from recorded *contracts*, not bytes:** ids, sync tokens and timestamps differ every run.

## Terms: the pattern

- **The usual case:** every vendor allows the customer to export its own data, and reverse-engineering
  clauses target the vendor's software, not a customer observing its own traffic.
- **The real risks:**
  - "don't use the API to build a competing product" clauses (HubSpot, Google, Slack, Xero,
    Salesforce);
  - benchmarking clauses (Oracle/NetSuite, ServiceNow, Zendesk, Salesforce);
  - scraping a UI outside the API.

Counsel reviews each tool's clauses before it's observed ([ip-clean-room.md](../plans/ip-clean-room.md)).

## Formats to add, by value

1. Salesforce Flow XML, then Apex.
2. Power Automate and Logic Apps JSON (an adapter, like n8n's).
3. Make blueprints; Zapier where it can be read.
4. Google Apps Script (the JS frontend, with Google's services).
5. SuiteScript, with NetSuite's SDF XML.
6. SQL dialects: SOQL, SuiteQL.
7. ServiceNow update sets.
8. Zendesk, HubSpot and Jira rule JSON (one adapter each, cheap).
9. Shopify Liquid and Functions.
10. Excel formulas and VBA (valuable, hard).
11. CAD scripting.

## Other issues

- **Exit gaps:** QuickBooks and Xero attachments and audit trails; Salesforce field history (18 months
  without an add-on); Slack DMs; CAD design intent.
- **Backfills take days** under daily limits.
- **Sandboxes:** free for Salesforce (developer), ServiceNow, Stripe, DocuSign, Xero, Shopify and
  Microsoft 365; paid for NetSuite and Zendesk.
- **Plan-tier gating can change the business case:** Salesforce API access on lower editions, audit
  logs on Enterprise tiers.
