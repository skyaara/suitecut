// What four judges found when they were asked to break the benchmark, and what was done about
// each finding. research/findings.json was written from the judges' reports and the
// fixes that followed; this shapes it for the benchmark map.
import file from './research/findings.json'

export type Severity = 'blocker' | 'major' | 'minor'
export type Outcome = 'fixed' | 'part' | 'limit' | 'kept'

export interface Finding {
  id: string
  judge: string
  severity: Severity
  /** What kind of fault it is: fairness, cheating, a grader that rejects right work. */
  area: string
  app: string
  task: string | null
  /** What was wrong. */
  title: string
  /** How the judge showed it. */
  evidence: string
  /** The fix the judge asked for. */
  asked: string
  outcome: Outcome
  /** What was done. */
  did: string
}

/** The severities from the worst down, with the word a card shows for each. */
export const severities: { key: Severity; name: string; many: string }[] = [
  { key: 'blocker', name: 'Blocker', many: 'blockers' },
  { key: 'major', name: 'Major', many: 'major' },
  { key: 'minor', name: 'Minor', many: 'minor' },
]

/** The outcomes, with the words a card shows for each. */
export const outcomes: { key: Outcome; name: string; long: string }[] = [
  { key: 'fixed', name: 'Fixed', long: 'Fixed' },
  { key: 'part', name: 'Fixed in part', long: 'Fixed in part' },
  { key: 'limit', name: 'Stated as a limit', long: 'Stated as a limit in the track’s README' },
  { key: 'kept', name: 'Kept', long: 'Kept, because it is the behaviour under test' },
]

const isSeverity = (value: string): value is Severity =>
  severities.some((severity) => severity.key === value)
const isOutcome = (value: string): value is Outcome =>
  outcomes.some((outcome) => outcome.key === value)
const rank = (finding: Finding): number =>
  severities.findIndex((severity) => severity.key === finding.severity)

/** Every finding, in the order of the file. */
export const findings: Finding[] = file.findings.map((finding) => {
  const { severity, outcome } = finding
  if (!isSeverity(severity) || !isOutcome(outcome))
    throw new Error(`Finding ${finding.id} has a severity or an outcome the map does not know`)
  return { ...finding, severity, outcome }
})

export const severityName = (finding: Finding): string =>
  severities.find((severity) => severity.key === finding.severity)?.name ?? finding.severity
export const outcomeName = (finding: Finding): string =>
  outcomes.find((outcome) => outcome.key === finding.outcome)?.name ?? finding.outcome

/** How many findings have a severity and an outcome. Either can be left out, to count all. */
export const tally = (severity?: Severity, outcome?: Outcome): number =>
  findings.filter(
    (finding) =>
      (severity === undefined || finding.severity === severity) &&
      (outcome === undefined || finding.outcome === outcome),
  ).length

/** A list of findings from the worst down, keeping the file's order within a severity. */
const worstFirst = (list: Finding[]): Finding[] =>
  [...list].sort((first, second) => rank(first) - rank(second))

/** The four judges in the order of the file, each with its findings from the worst down. */
export const judges = [...new Set(findings.map((finding) => finding.judge))].map((name) => {
  const own = worstFirst(findings.filter((finding) => finding.judge === name))
  return {
    name,
    // A judge's findings are numbered under one prefix, which is the card's id too.
    id: `judge-${(own[0]?.id ?? name).replace(/-\d+$/, '')}`,
    findings: own,
    counts: severities
      .map((severity) => ({
        ...severity,
        count: own.filter((finding) => finding.severity === severity.key).length,
      }))
      .filter((severity) => severity.count > 0),
  }
})

export const blockers = findings.filter((finding) => finding.severity === 'blocker')

/** The findings that were not fixed outright, by outcome, each from the worst down. */
export const open = outcomes
  .filter((outcome) => outcome.key !== 'fixed')
  .map((outcome) => ({
    ...outcome,
    findings: worstFirst(findings.filter((finding) => finding.outcome === outcome.key)),
  }))

/** The id a finding is linked by. */
export const anchor = (finding: Finding): string => `finding-${finding.id}`
