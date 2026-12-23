/**
 * What a section of the benchmark map is about, which picks the colour of its box: our own
 * benchmark, research into what to measure, a benchmark other people publish, or none of these.
 * The colours are set once, in the map page's global styles.
 */
export type SectionKind = 'ours' | 'research' | 'public' | 'plain'
