"""Link from the published JIT notes to files outside the documentation tree."""

from pathlib import Path, PurePosixPath
import re


# Preserve fragments (including GitHub line ranges) and relative links in
# the Markdown checkout. Only rewrite inline links to existing repo files.
_REPO_LINK = re.compile(r"(?<=\]\()\.\./\.\./([\w./-]+)(?=[#)])")


def on_page_markdown(markdown, *, page, config, **kwargs):
    if PurePosixPath(page.file.src_uri).parent != PurePosixPath("internals"):
        return markdown
    root = Path(config["docs_dir"]).parent
    repo = config["repo_url"].rstrip("/")

    def published_link(match):
        path = PurePosixPath(match.group(1))
        if path.is_absolute() or ".." in path.parts or not (root / path).is_file():
            # Keep unresolved paths visible to MkDocs strict validation.
            return match.group(0)
        return f"{repo}/blob/master/{path}"

    return _REPO_LINK.sub(published_link, markdown)
