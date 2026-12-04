import { docsPages, readDocsSearchEntries } from "./content";

type SearchEntry = {
  slug: string;
  section?: string;
  title: string;
  context: string;
  text: string;
};

const guides: SearchEntry[] = docsPages.map((page) => ({
  slug: page.slug,
  title: page.title,
  context: page.group,
  text: page.description
}));

function buildIndex() {
  return readDocsSearchEntries().map((entry) => {
    const text = entry.text.replace(/\s+/g, " ").trim();
    return {
      ...entry,
      text,
      titleKey: entry.title.toLowerCase(),
      contextKey: entry.context.toLowerCase(),
      textKey: text.toLowerCase()
    };
  });
}

let index: ReturnType<typeof buildIndex> | undefined;

function excerpt(text: string, match: number) {
  const start =
    match > 38 ? Math.max(0, text.lastIndexOf(" ", match - 28) + 1) : 0;
  const end =
    text.length > start + 140
      ? text.lastIndexOf(" ", start + 140)
      : text.length;
  const cut = end > start ? end : Math.min(text.length, start + 140);
  return `${start ? "…" : ""}${text.slice(start, cut)}${cut < text.length ? "…" : ""}`;
}

export function searchDocs(query: string) {
  const phrase = query.trim().toLowerCase().replace(/\s+/g, " ");
  if (!phrase) return { terms: [], results: guides };

  const terms = [...new Set(phrase.split(" "))].sort(
    (a, b) => b.length - a.length
  );
  index ??= buildIndex();
  const matches = [];
  for (const entry of index) {
    const { titleKey, textKey, contextKey } = entry;
    let score = 0;
    let localMatch = false;
    let offset = textKey.indexOf(phrase);
    for (const term of terms) {
      const position = textKey.indexOf(term);
      if (titleKey.includes(term)) {
        localMatch = true;
        score += titleKey.startsWith(term) ? 18 : 12;
      } else if (position !== -1) {
        localMatch = true;
        score += 4;
      } else if (contextKey.includes(term)) {
        score += 1;
      } else {
        score = 0;
        break;
      }
      if (offset === -1) offset = position;
    }
    if (!score || !localMatch) continue;
    if (titleKey === phrase) score += 60;
    else if (titleKey.startsWith(phrase)) score += 30;
    else if (titleKey.includes(phrase)) score += 15;
    matches.push({ entry, score, offset });
  }
  const results = matches
    .sort((a, b) => b.score - a.score)
    .slice(0, 10)
    .map(({ entry, offset }): SearchEntry => ({
      ...entry,
      text: excerpt(entry.text, offset)
    }));
  return { terms, results };
}
