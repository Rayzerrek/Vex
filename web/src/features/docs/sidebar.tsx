import { useState } from "react";
import { Link } from "@tanstack/react-router";
import { ListIcon } from "@phosphor-icons/react/dist/csr/List";
import { XIcon } from "@phosphor-icons/react/dist/csr/X";
import { ArrowUpRightIcon } from "@phosphor-icons/react/dist/csr/ArrowUpRight";
import { guidePath, repository } from "../../routes";
import { docsPages } from "./content";
import { DocsSearch } from "./search";

const groups = [...new Set(docsPages.map((page) => page.group))].map(
  (group) => ({
    group,
    pages: docsPages.filter((page) => page.group === group)
  })
);

export function DocsSidebar({ slug }: { slug: string }) {
  const [open, setOpen] = useState(false);

  return (
    <aside className="docs-sidebar">
      <div className="docs-sidebar-tools">
        <span className="docs-mobile-title">Documentation</span>
        <DocsSearch />
        <button
          className="docs-menu-toggle icon-button"
          type="button"
          aria-expanded={open}
          aria-controls="docs-sidebar-links"
          aria-label={
            open
              ? "Close documentation navigation"
              : "Open documentation navigation"
          }
          onClick={() => setOpen(!open)}
        >
          {open ? (
            <XIcon aria-hidden="true" />
          ) : (
            <ListIcon aria-hidden="true" />
          )}
        </button>
      </div>
      <div
        className={`docs-sidebar-links ${open ? "is-open" : ""}`}
        id="docs-sidebar-links"
      >
        <nav aria-label="Documentation">
          {groups.map(({ group, pages }) => (
            <div className="docs-nav-group" key={group}>
              <h2>{group}</h2>
              {pages.map((item) => (
                <Link
                  key={item.slug}
                  to={guidePath(item.slug)}
                  aria-current={item.slug === slug ? "page" : undefined}
                  onClick={() => setOpen(false)}
                >
                  {item.title}
                </Link>
              ))}
            </div>
          ))}
        </nav>
        <a
          className="docs-source"
          href={`${repository}/tree/main/web/src/features/docs`}
        >
          Edit these docs <ArrowUpRightIcon aria-hidden="true" />
        </a>
      </div>
    </aside>
  );
}
