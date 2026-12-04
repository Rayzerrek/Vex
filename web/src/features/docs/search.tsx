import {
  useEffect,
  useId,
  useMemo,
  useRef,
  useState,
  type KeyboardEvent
} from "react";
import { Link } from "@tanstack/react-router";
import { ArrowBendDownLeftIcon } from "@phosphor-icons/react/dist/csr/ArrowBendDownLeft";
import { FileTextIcon } from "@phosphor-icons/react/dist/csr/FileText";
import { HashIcon } from "@phosphor-icons/react/dist/csr/Hash";
import { MagnifyingGlassIcon } from "@phosphor-icons/react/dist/csr/MagnifyingGlass";
import { XIcon } from "@phosphor-icons/react/dist/csr/X";
import { guidePath } from "../../routes";
import { searchDocs } from "./search-index";

function Highlight({ text, pattern }: { text: string; pattern?: RegExp }) {
  if (!pattern) return text;
  const parts = [];
  let end = 0;
  for (const match of text.matchAll(pattern)) {
    parts.push(text.slice(end, match.index));
    parts.push(<mark key={match.index}>{match[0]}</mark>);
    end = match.index + match[0].length;
  }
  parts.push(text.slice(end));
  return parts;
}

export function DocsSearch() {
  const id = useId();
  const dialog = useRef<HTMLDialogElement>(null);
  const input = useRef<HTMLInputElement>(null);
  const scrollArea = useRef<HTMLDivElement>(null);
  const options = useRef<HTMLDivElement>(null);
  const [query, setQuery] = useState("");
  const [active, setActive] = useState(0);
  const { terms, results } = useMemo(() => searchDocs(query), [query]);
  const pattern = useMemo(
    () =>
      terms.length
        ? new RegExp(
            terms
              .map((term) => term.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"))
              .join("|"),
            "gi"
          )
        : undefined,
    [terms]
  );
  const listId = `${id}-results`;

  function openSearch() {
    const panel = dialog.current;
    if (!panel) return;
    if (!panel.open) {
      setQuery("");
      setActive(0);
      panel.showModal();
      if (scrollArea.current) scrollArea.current.scrollTop = 0;
    }
    input.current?.focus();
  }

  useEffect(() => {
    function shortcut(event: globalThis.KeyboardEvent) {
      if (
        !event.isComposing &&
        !event.altKey &&
        !event.shiftKey &&
        (event.ctrlKey || event.metaKey) &&
        event.key.toLowerCase() === "k"
      ) {
        event.preventDefault();
        openSearch();
      }
    }
    window.addEventListener("keydown", shortcut);
    return () => window.removeEventListener("keydown", shortcut);
  }, []);

  function handleInputKey(event: KeyboardEvent<HTMLInputElement>) {
    if (
      event.nativeEvent.isComposing ||
      event.altKey ||
      event.ctrlKey ||
      event.metaKey ||
      !results.length
    )
      return;
    if (event.key === "Enter") {
      event.preventDefault();
      (
        options.current?.children[active] as HTMLAnchorElement | undefined
      )?.click();
    } else if (event.key === "ArrowDown" || event.key === "ArrowUp") {
      event.preventDefault();
      const direction = event.key === "ArrowDown" ? 1 : -1;
      const next = (active + direction + results.length) % results.length;
      setActive(next);
      options.current?.children[next]?.scrollIntoView({
        block: "nearest",
        behavior: "instant"
      });
    }
  }

  return (
    <>
      <button
        type="button"
        className="docs-search-trigger"
        aria-haspopup="dialog"
        aria-keyshortcuts="Control+K Meta+K"
        onClick={openSearch}
      >
        <MagnifyingGlassIcon aria-hidden="true" />
        <span>Search docs</span>
        <kbd aria-hidden="true">Ctrl K</kbd>
      </button>
      <dialog
        ref={dialog}
        className="docs-search-dialog"
        aria-label="Search documentation"
        onClick={(event) => {
          if (event.target === event.currentTarget) dialog.current?.close();
        }}
      >
        <div className="docs-search-panel">
          <div className="docs-search-field">
            <MagnifyingGlassIcon aria-hidden="true" />
            <input
              ref={input}
              role="combobox"
              aria-label="Search documentation"
              aria-autocomplete="list"
              aria-expanded={results.length > 0}
              aria-controls={listId}
              aria-activedescendant={
                results.length ? `${listId}-${active}` : undefined
              }
              placeholder="Search the Vex guide…"
              autoComplete="off"
              autoCapitalize="none"
              spellCheck={false}
              inputMode="search"
              enterKeyHint="search"
              value={query}
              onChange={(event) => {
                setQuery(event.target.value);
                setActive(0);
                if (scrollArea.current) scrollArea.current.scrollTop = 0;
              }}
              onKeyDown={handleInputKey}
            />
            <button
              type="button"
              className="docs-search-close"
              aria-label="Close search"
              onClick={() => dialog.current?.close()}
            >
              <XIcon aria-hidden="true" />
            </button>
          </div>
          <div className="docs-search-results" ref={scrollArea}>
            <p className="sr-only" role="status">
              {terms.length && results.length
                ? `${results.length} ${results.length === 1 ? "result" : "results"} shown`
                : ""}
            </p>
            {results.length ? (
              <p className="docs-search-label">
                {terms.length ? "Top matches" : "Browse guides"}
              </p>
            ) : (
              <div className="docs-search-empty" role="status">
                <p>No matching results</p>
                <p>Try a shorter query, like “shell”, “theme”, or “panes”.</p>
              </div>
            )}
            <div
              id={listId}
              ref={options}
              role="listbox"
              aria-label="Documentation results"
              hidden={!results.length}
            >
              {results.map((result, i) => (
                <Link
                  key={`${result.slug}#${result.section ?? ""}`}
                  id={`${listId}-${i}`}
                  className="docs-search-result"
                  to={guidePath(result.slug)}
                  hash={result.section}
                  tabIndex={-1}
                  role="option"
                  aria-selected={i === active}
                  aria-labelledby={`${listId}-${i}-title`}
                  aria-describedby={`${listId}-${i}-context`}
                  onPointerMove={(event) => {
                    if (event.pointerType === "mouse" && i !== active)
                      setActive(i);
                  }}
                  onClick={(event) => {
                    if (
                      !event.ctrlKey &&
                      !event.metaKey &&
                      !event.altKey &&
                      !event.shiftKey
                    )
                      dialog.current?.close();
                  }}
                >
                  {result.section ? (
                    <HashIcon aria-hidden="true" />
                  ) : (
                    <FileTextIcon aria-hidden="true" />
                  )}
                  <span className="docs-search-result-copy">
                    <span
                      className="docs-search-context"
                      id={`${listId}-${i}-context`}
                    >
                      {result.context}
                    </span>
                    <span
                      className="docs-search-title"
                      id={`${listId}-${i}-title`}
                    >
                      <Highlight text={result.title} pattern={pattern} />
                    </span>
                    <span className="docs-search-excerpt">
                      <Highlight text={result.text} pattern={pattern} />
                    </span>
                  </span>
                  <ArrowBendDownLeftIcon
                    className="docs-search-enter"
                    aria-hidden="true"
                  />
                </Link>
              ))}
            </div>
          </div>
          <div className="docs-search-hints" aria-hidden="true">
            <span>
              <kbd>↑</kbd> <kbd>↓</kbd> Navigate
            </span>
            <span>
              <kbd>↵</kbd> Open
            </span>
            <span>
              <kbd>Esc</kbd> Close
            </span>
          </div>
        </div>
      </dialog>
    </>
  );
}
