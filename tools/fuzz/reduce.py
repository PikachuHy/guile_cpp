#!/usr/bin/env python3
"""S-expression delta debugger for minimizing differential fuzz failures."""

from typing import Callable, List, Tuple, Union


SExp = Union[str, List["SExp"]]


def tokenize(src: str) -> List[str]:
    tokens: List[str] = []
    i = 0
    n = len(src)
    while i < n:
        c = src[i]
        if c.isspace():
            i += 1
        elif c == ";":
            while i < n and src[i] != "\n":
                i += 1
        elif c in "()":
            tokens.append(c)
            i += 1
        elif c in "'`,":
            if c == "," and i + 1 < n and src[i + 1] == "@":
                tokens.append(",@")
                i += 2
            else:
                tokens.append(c)
                i += 1
        elif c == '"':
            j = i + 1
            while j < n:
                if src[j] == "\\" and j + 1 < n:
                    j += 2
                elif src[j] == '"':
                    j += 1
                    break
                else:
                    j += 1
            tokens.append(src[i:j])
            i = j
        elif c == "#" and i + 1 < n and src[i + 1] == "\\":
            j = i + 2
            if j < n:
                first_alnum = src[j].isalnum()
                j += 1
                if first_alnum:
                    while j < n and src[j].isalnum():
                        j += 1
            tokens.append(src[i:j])
            i = j
        elif c == "#" and i + 1 < n and src[i + 1] == "|":
            # Nested block comment #| ... |#
            depth = 1
            j = i + 2
            while j + 1 < n and depth > 0:
                if src[j] == "#" and src[j + 1] == "|":
                    depth += 1
                    j += 2
                elif src[j] == "|" and src[j + 1] == "#":
                    depth -= 1
                    j += 2
                else:
                    j += 1
            i = j if depth == 0 else n
        elif c == "#" and i + 1 < n and src[i + 1] == "!":
            # Scsh block comment #! ... !#
            end = src.find("!#", i + 2)
            i = (end + 2) if end != -1 else n
        elif c == "#" and i + 1 < n and src[i + 1] == "{":
            # Extended symbol #{ ... }# with backslash escapes (e.g. #{\}#}#)
            j = i + 2
            while j < n:
                if src[j] == "\\" and j + 1 < n:
                    j += 2
                elif src[j] == "}" and j + 1 < n and src[j + 1] == "#":
                    j += 2
                    break
                else:
                    j += 1
            tokens.append(src[i:j])
            i = j
        elif c == "#" and i + 1 < n and src[i + 1] == "(":
            tokens.append("#(")
            i += 2
        elif c == "#" and i + 1 < n and src[i + 1] == ";":
            tokens.append("#;")
            i += 2
        else:
            j = i
            while j < n and not src[j].isspace() and src[j] not in "();\"":
                j += 1
            if c == "#" and j < n and src[j] == "(":
                tokens.append(src[i:j + 1])
                i = j + 1
            else:
                tokens.append(src[i:j])
                i = j
    return tokens


def parse_all(src: str) -> List[SExp]:
    toks = tokenize(src)
    pos = 0

    def parse_one() -> SExp:
        nonlocal pos
        if pos >= len(toks):
            return ""
        t = toks[pos]
        pos += 1
        if t == "(" or (t.startswith("#") and t.endswith("(")):
            lst: List[SExp] = [] if t == "(" else ["__PREFIX_VEC__", t]
            while pos < len(toks) and toks[pos] != ")":
                lst.append(parse_one())
            if pos < len(toks) and toks[pos] == ")":
                pos += 1
            return lst
        if t in ("'", "`", ",", ",@", "#;"):
            if pos >= len(toks):
                return t
            return ["__QUOTE__", t, parse_one()]
        return t

    forms: List[SExp] = []
    while pos < len(toks):
        forms.append(parse_one())
    return forms


def unparse(node: SExp) -> str:
    if isinstance(node, str):
        return node
    if len(node) == 3 and node[0] == "__QUOTE__":
        return f"{node[1]}{unparse(node[2])}"
    if len(node) >= 2 and node[0] == "__PREFIX_VEC__":
        return f"{node[1]}" + " ".join(unparse(x) for x in node[2:]) + ")"
    return "(" + " ".join(unparse(x) for x in node) + ")"


def unparse_all(forms: List[SExp]) -> str:
    return "\n".join(unparse(f) for f in forms) + "\n"


def reduce_source(src: str, is_interesting: Callable[[str], bool], max_iters: int = 8) -> str:
    forms = parse_all(src)
    if not is_interesting(unparse_all(forms)):
        return src

    # Pass 1: remove top-level forms (from the back to keep harness/defs until unused)
    changed = True
    iters = 0
    while changed and iters < max_iters:
        changed = False
        iters += 1
        i = len(forms) - 1
        while i >= 0:
            if len(forms) <= 1:
                break
            cand = forms[:i] + forms[i + 1 :]
            if is_interesting(unparse_all(cand)):
                forms = cand
                changed = True
            i -= 1

    # Pass 2: shrink subexpressions inside each remaining form
    def shrink_node(get_root, set_root, node: SExp) -> bool:
        if isinstance(node, str):
            # Try shrinking large positive integer loop bounds
            if node.isdigit() and int(node) > 4:
                for smaller in ("2", "4", "1", "0"):
                    set_root(smaller)
                    if is_interesting(unparse_all(forms)):
                        return True
                set_root(node)
            return False
        if not node or node[0] in ("__QUOTE__", "__PREFIX_VEC__"):
            return False

        # Try replacing entire compound expression with simple constants
        for repl in ("0", "#f", "'()"):
            set_root(repl)
            if is_interesting(unparse_all(forms)):
                return True
        set_root(node)

        # Try replacing with one of its direct subexpressions (e.g. unwrap let/begin/if)
        for child in node[1:]:
            set_root(child)
            if is_interesting(unparse_all(forms)):
                return True
        set_root(node)

        # Recurse into children
        made_progress = False
        for idx in range(len(node)):
            orig = node[idx]
            def setter(val, n=node, k=idx):
                n[k] = val
            if shrink_node(lambda n=node, k=idx: n[k], setter, orig):
                made_progress = True
        return made_progress

    for _ in range(3):
        progress = False
        for i in range(len(forms)):
            def setter(val, idx=i):
                forms[idx] = val
            if shrink_node(lambda idx=i: forms[idx], setter, forms[i]):
                progress = True
        if not progress:
            break

    return unparse_all(forms)
