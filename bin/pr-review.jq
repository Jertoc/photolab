# How bin/pr-status and bin/finish-pr read the reviews recorded on a PR.
#
# A review comment starts with a heading such as "## Fresh AI review — Ready"
# or "## Re-review after the CI failure — Changes requested", then states both
# full SHAs, as "Head `SHA`, base `SHA`" at the start of a line, or as
# "- Head: `SHA`" with "- Base: `SHA`" on the very next line. The verdict must
# end the heading after a dash or colon, and any other verdict, such as "Not
# ready", counts as not Ready. The last head/base pair is the final one.
#
# There are two readers, both for the JSON of `gh pr view --json comments`:
# - `merge_reviews` decides whether bin/finish-pr may merge. It accepts only the
#   form above, and a comment that looks like a review in any other form gets
#   the verdict "unreadable", so that an older Ready can't decide.
# - `reviews` is what bin/pr-status shows. It also finds SHAs inside a sentence,
#   a heading further down, and the older line "Fresh review approved head `SHA`
#   against live base `SHA`". Nothing merges because of it.

# Anyone can comment on a public repository, so a review counts only when its
# author has write access.
def has_write_access: .authorAssociation | IN("OWNER", "MEMBER", "COLLABORATOR");

# The lines outside code fences, with an empty line in place of each fence.
# `unsure` is true when a list, a quote or HTML could make GitHub see the fences
# in other places than this does.
def unfenced:
    reduce (gsub("\r\n?"; "\n") | split("\n"))[] as $line ({fence: null, lines: [], unsure: false};
        ($line | capture("^(?<indent> {0,3})(?<mark>`{3,}|~{3,})(?<rest>.*)$") // null) as $mark |
        if .fence == null then
            if $mark != null and ($mark.mark[:1] == "~" or ($mark.rest | contains("`") | not)) then
                .fence = $mark | .lines += [""]
            else
                .lines += [$line] |
                if $line | test("^\\s*(?:(?:[-*+]|[0-9]+[.)])\\s+|>\\s*)+(?:`{3}|~{3})|^ {0,3}<(?![a-z][a-z0-9+.-]*:)"; "i")
                then .unsure = true else . end
            end
        else
            (.fence.indent | length) as $indent |
            if $line | test("\\S") and (test("^ {\($indent)}") | not) then .unsure = true else . end |
            if $mark != null and $mark.mark[:1] == .fence.mark[:1]
               and ($mark.mark | length) >= (.fence.mark | length) and ($mark.rest | test("^\\s*$"))
            then .fence = null else . end
        end);

def is_heading: test("^ {0,3}#{1,6}[ \t]");
def is_review_heading: is_heading and test("\\breview\\b"; "i");
def verdict:
    (capture("(?:\\s[—–-]|:)\\s*\\**\\s*(?<v>ready|changes requested)\\s*\\**\\s*$"; "i").v // "" | ascii_downcase) as $v |
    if test("\\bnot\\W*ready"; "i") then "Not Ready (unrecognized verdict)"
    elif $v == "ready" then "Ready"
    elif $v == "changes requested" then "Changes requested"
    else "Not Ready (unrecognized verdict)"
    end;

# A line with only one of the two SHAs, such as "- Head: `SHA`". Nothing but
# punctuation or a remark in brackets may follow the SHA.
def sha_line($name):
    capture("^(?:[-*+]\\s+)?\\**\($name)\\**:\\**\\s*`(?<\($name)>[0-9a-f]{40})`\\**\\s*(?:$|[.,;(])(?!.*[0-9a-f]{40})"; "i");
# The last head and base in the documented forms in an array of lines, or {}.
# A line without a list marker must start its paragraph: right under a quote,
# GitHub shows it as part of the quote.
def stated_shas:
    . as $lines |
    [range(length) as $i |
     select(($lines[$i] | test("^[-*+]\\s")) or $i == 0 or ($lines[$i - 1] | test("^\\s*$") or is_heading)) |
     ($lines[$i] | capture("^(?:[-*+]\\s+)?\\**head\\**\\s+`(?<head>[0-9a-f]{40})`\\**,\\s+\\**base\\**\\s+`(?<base>[0-9a-f]{40})`\\**\\s*(?:$|[.,;(])"; "i")),
     (($lines[$i] | sha_line("head")) + ($lines[$i + 1] // "" | sha_line("base")))
    ] | last // {};

# True for text that seems to give or take back a verdict, in any form. This
# looks inside quotes and code fences too: stopping by mistake is safe.
def looks_like_review:
    gsub("[*_~`\\\\]"; "") |
    test("\\bchanges\\W+requested|\\brequest(?:ing|ed)?\\W+changes|\\bnot\\W*ready\\b|\\bverdict\\b"; "i")
    or any(splits("[\r\n]+");
        test("^\\W*#.*\\breview"; "i")
        or test("^\\W*(?:h[1-6]\\W+)?(?:(?:the|this|my|a|an|fresh|new|final|second|quick|code|ai)\\s+)*(?:re-?)?review\\b.*\\b(?:ready|approve|block|reject|request|withdr|fail)"; "i"));

def merge_receipt:
    . as $body | unfenced as $text |
    ([$text.lines[] | select(test("\\S"))][0] // "") as $first |
    if $first | is_review_heading then
        ($first | verdict) as $verdict |
        if $verdict == "Ready"
           and ($text.unsure or ([$text.lines[] | select(is_review_heading and test("\\b(?:ready|changes requested)\\b"; "i"))] | length > 1))
        then {verdict: "unreadable"}
        else {verdict: $verdict} + ($text.lines | stated_shas)
        end
    elif $body | looks_like_review then {verdict: "unreadable"}
    else empty
    end;
# The reviews that decide about a merge, oldest first.
def merge_reviews: [.comments[] | select(has_write_access) | .body | merge_receipt];

def receipt:
    unfenced.lines as $lines |
    ([$lines[] | select(is_heading)][0] // "") as $heading |
    if $heading | is_review_heading then
        {verdict: ($heading | verdict)}
        + ([range($lines | length) as $i |
            ($lines[$i] | capture("\\bhead `(?<head>[0-9a-f]{40})`[^`]*base `(?<base>[0-9a-f]{40})`"; "gi")),
            ($lines[$i:$i + 2] | stated_shas | select(. != {}))
           ] | last // {})
    else
        [$lines[] | capture("^\\s*(?:>\\s*)?fresh review approved head `(?<head>[0-9a-f]{40})` against (?:live )?base `(?<base>[0-9a-f]{40})`"; "i")]
        | last // empty | . + {verdict: "Ready"}
    end;
# The reviews to show, oldest first.
def reviews: [.comments[] | select(has_write_access) | .body | receipt];
# Who wrote the reviews that don't count, each account once.
def ignored_reviewers:
    [.comments[] | select(has_write_access | not) | select([.body | receipt] != [])
     | .author.login // "" | if . == "" then "an unknown account" else . end] | unique;
