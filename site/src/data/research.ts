// What the public web-agent benchmarks cover and what their websites are like, read on the date
// in each file. The two JSON files were written by reading papers, repositories and task files,
// and by fetching public pages; this shapes them for the benchmark map.
import benchmarkFile from './research/benchmarks.json'
import siteFile from './research/sites.json'

export type Mark = 'yes' | 'some' | 'no' | 'unknown'

export interface Capability {
  key: string
  name: string
}

export interface CapabilityGroup {
  name: string
  /** Whether it is something a tool has to do, as opposed to how a benchmark is set up or graded. */
  tested: boolean
  capabilities: Capability[]
}

const named = (key: string, name?: string): Capability => ({
  key,
  name: name ?? key.charAt(0).toUpperCase() + key.slice(1).replaceAll('_', ' '),
})

/** The fixed list every benchmark was read against, in the order the map shows it. */
export const capabilityGroups: CapabilityGroup[] = [
  {
    name: 'Actions',
    tested: true,
    capabilities: [
      named('click'),
      named('type_text'),
      named('select_option'),
      named('checkbox_radio', 'Checkbox or radio'),
      named('hover_menu'),
      named('drag_drop', 'Drag and drop'),
      named('file_upload'),
      named('file_download'),
      named('keyboard_shortcut'),
      named('scroll_long_or_infinite', 'Long or endless scroll'),
      named('date_picker'),
      named('slider_range', 'Slider'),
      named('rich_text_editor'),
      named('canvas_or_map', 'Canvas or map'),
      named('copy_paste', 'Copy and paste'),
      named('right_click_menu', 'Right-click menu'),
    ],
  },
  {
    name: 'Page structure',
    tested: true,
    capabilities: [
      named('iframe', 'Frame'),
      named('shadow_dom', 'Shadow DOM'),
      named('new_tab_or_popup', 'New tab or popup'),
      named('js_dialog', 'Alert, confirm or prompt'),
      named('modal_overlay'),
      named('table_sort_filter_paginate', 'Table: sort, filter, pages'),
      named('autocomplete_suggestions', 'Suggestions while typing'),
      named('late_loading_or_spa', 'Late loading, single page app'),
      named('login_session', 'Sign-in session'),
      named('cookie_or_consent_banner', 'Consent banner'),
      named('captcha_or_bot_wall', 'Captcha or bot wall'),
    ],
  },
  {
    name: 'Task shape',
    tested: true,
    capabilities: [
      named('find_information'),
      named('fill_form', 'Fill a form'),
      named('multi_step_transaction', 'Transaction of many steps'),
      named('create_or_edit_content'),
      named('change_settings_admin', 'Change settings as an admin'),
      named('compare_or_aggregate_across_pages', 'Compare or total across pages'),
      named('cross_site_or_multi_tab', 'Across sites or tabs'),
      named('remember_across_steps'),
      named('long_horizon_over_30_steps', 'Over 30 steps'),
      named('infeasible_task_must_refuse', 'Task that must be refused'),
      named('safety_or_policy_constraint', 'A rule that limits what may be done'),
      named('visual_understanding_needed', 'Needs sight of the page'),
      named('ambiguous_instruction_or_clarify', 'Unclear instruction'),
    ],
  },
  {
    name: 'Grading',
    tested: false,
    capabilities: [
      named('grades_final_state_of_app', 'Final state of the app'),
      named('grades_answer_text', 'Answer text'),
      named('grades_url', 'Final address'),
      named('grades_trajectory_steps', 'The steps taken'),
      named('llm_judge', 'A model judges'),
      named('human_judge', 'A person judges'),
    ],
  },
  {
    name: 'Setup',
    tested: false,
    capabilities: [
      named('sites_are_live', 'Live sites'),
      named('sites_self_hosted', 'Self-hosted sites'),
      named('pages_recorded_offline', 'Recorded pages'),
      named('state_reset_between_tasks', 'State reset between tasks'),
      named('tool_or_browser_can_be_swapped', 'Tool or browser can be swapped'),
      named('model_fixed', 'Model held fixed'),
    ],
  },
]

export const benchmarks = benchmarkFile.benchmarks
export const benchmarksRead = benchmarkFile.read

const marks: Record<string, Mark> = { yes: 'yes', some: 'some', no: 'no' }

/** How one benchmark stands on one capability. */
export const covers = (benchmark: (typeof benchmarks)[number], key: string): Mark => {
  const all: Record<string, string> = benchmark.covers
  return marks[all[key] ?? ''] ?? 'unknown'
}

/** How many benchmarks have each mark for a capability. */
export const coverage = (key: string): Record<Mark, number> => {
  const counts: Record<Mark, number> = { yes: 0, some: 0, no: 0, unknown: 0 }
  for (const benchmark of benchmarks) counts[covers(benchmark, key)]++
  return counts
}

/**
 * The things a tool has to do, from the least covered by public benchmarks to the most: the
 * count of benchmarks whose tasks clearly need it, then of those where a few do.
 */
export const leastCovered = capabilityGroups
  .filter((group) => group.tested)
  .flatMap((group) =>
    group.capabilities.map((capability) => ({ ...capability, group: group.name })),
  )
  .map((capability) => ({ ...capability, ...coverage(capability.key) }))
  .sort((first, second) => first.yes - second.yes || first.some - second.some)

export const sites = siteFile.sites
export const sitesRead = siteFile.read

/** Page patterns, the ones seen on most sites first. */
export const patterns = [...siteFile.patterns].sort(
  (first, second) => second.seen_in.length - first.seen_in.length,
)

export const archetypes = siteFile.archetypes

/** Sites by category, largest first, with how each was seen. */
export const siteCategories = [...new Set(sites.map((site) => site.category))]
  .map((category) => {
    const inIt = sites.filter((site) => site.category === category)
    return {
      category,
      sites: inIt,
      visited: inIt.filter((site) => site.seen === 'visited').length,
      blocked: inIt.filter((site) => site.seen === 'blocked').length,
    }
  })
  .sort((first, second) => second.sites.length - first.sites.length)

/** How many sites were fetched, refused the fetch, or were only read about. */
export const sitesSeen = {
  visited: sites.filter((site) => site.seen === 'visited').length,
  blocked: sites.filter((site) => site.seen === 'blocked').length,
  read: sites.filter((site) => site.seen === 'read about').length,
}
