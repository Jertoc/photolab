# How bin/pr-status and bin/finish-pr read the reviews recorded on a PR.
#
# A review comment starts with a heading such as "## Fresh AI review — Ready"
# or "## Re-review after the CI failure — Changes requested". Directly below it
# come both full SHAs, as "Head `SHA`, base `SHA`" on one line, or as
# "- Head: `SHA`" with "- Base: `SHA`" on the very next line. The verdict must
# end the heading after a dash or colon, and any other verdict, such as "Not
# ready", counts as not Ready.
#
# There are two readers, both for the JSON of `gh pr view --json comments`:
# - `merge_reviews` decides whether bin/finish-pr may merge. It accepts only the
#   form above. The rest of the comment may not name any other full SHA, whatever
#   is around it, nor hold another verdict or review heading. It doesn't interpret
#   Markdown, so a quote or code fence can stop a merge too. Free text can't be
#   understood fully: its author must not contradict the heading in it.
# - `reviews` is what bin/pr-status shows. It also finds SHAs further down, a
#   heading further down, and the older line "Fresh review approved head `SHA`
#   against live base `SHA`". Nothing merges because of it.

# Anyone can comment on a public repository, so a review counts only when its
# author has write access.
def has_write_access: .authorAssociation | IN("OWNER", "MEMBER", "COLLABORATOR");

def lines: gsub("\r\n?"; "\n") | split("\n");
def is_review_heading: test("^ {0,3}#{1,6}[ \t].*\\breview\\b"; "i");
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
    capture("^[\\s>]*(?:[-*+]\\s+)?\\**\($name)\\**:\\**\\s*`(?<\($name)>[0-9a-f]{40})`\\**\\s*(?:$|[.,;(])(?!.*[0-9a-f]{40})"; "i");
# Every head and base given together in an array of lines, also in a sentence.
def sha_pairs:
    . as $lines | range(length) as $i |
    ($lines[$i] | capture("\\bhead\\** `(?<head>[0-9a-f]{40})`[^`]*base\\** `(?<base>[0-9a-f]{40})`"; "gi")),
    (($lines[$i] | sha_line("head")) + ($lines[$i + 1] // "" | sha_line("base")));

# The one form of a Ready heading that merges: plain words, one dash or colon, the
# verdict. Another dash or colon before it can hide another verdict.
def is_ready_heading:
    test("^ {0,3}#{1,6}(?:[ \t]+[\\w#`][\\w#`'./,-]*)+(?:[ \t]+[—–-]|:)[ \t]*\\**ready\\**[ \t]*$"; "i");

# Rough tests of free text, which stop too often rather than too rarely. They read
# the text of a Ready review and any comment that isn't in the documented form.
def plain: gsub("[*_~`\\\\]"; "");
def gives_other_verdict:
    plain | test("\\bchanges\\W+(?:are\\W+)?requested|\\brequest(?:ing|ed)?\\W+changes|\\bnot\\W*ready\\b|\\breview\\W+(?:(?:is|was|has\\W+been)\\W+)?(?:block|reject|withdr|fail)"; "i");
# Another verdict, also as "verdict: no", or a review heading in any markup: a line
# that starts like a heading or has a line of dashes below it, one with only a
# verdict, one that ends like "Re-review of the fix: Blocked", or one that starts
# like "Fresh review" and has a verdict further on.
def looks_like_review:
    "\\b(?:(?:re)?review|verdict|ready|approved|blocked|rejected|withdrawn)\\b" as $word |
    gives_other_verdict or (plain |
        test("\\bverdict(?:\\s*:|\\s+(?:is|was|[—–-]))|\($word)[^\n]*\n[ \t>]*(?:=+|-+)[ \t]*(?:\n|$)"; "i")
        or any(lines[]; test("^\\W*(?:#|h[1-6]\\b).*\($word)|^\\W*\($word)\\W*$"; "i")
            or test("\\b(?:re)?review\\b.*(?:\\s[—–-]|:)\\W*\\w+(?:\\W+\\w+){0,2}\\W*$"; "i")
            or test("^\\W*(?:h[1-6]\\W+)?(?:\\w+\\s+){0,3}(?:re-?)?review\\b.*\\b(?:ready|approve|block|reject|request|withdr|fail)"; "i")));

# The head and base at the start of an array of lines, in the documented forms.
def stated_shas:
    select(.[0] // "" | test("^[^\\s>]")) |
    (.[0] | capture("^(?:[-*+]\\s+)?\\**head\\**\\s+`(?<head>[0-9a-f]{40})`\\**,\\s+\\**base\\**\\s+`(?<base>[0-9a-f]{40})`\\**\\s*(?:$|[.,;(])"; "i")),
    (select(.[1] // "" | test("^[^\\s>]")) | (.[0] | sha_line("head")) + (.[1] | sha_line("base")));
def full_shas: [scan("[0-9a-f]{40,}"; "i")];
def skip_blank: .[(map(test("\\S")) | index(true)) // length:];

# The verdict of a review with its SHAs, or the `problem` that stops a merge.
def merge_receipt:
    (lines | skip_blank) as $lines | ($lines[0] // "") as $heading |
    if $heading | is_review_heading and verdict != "Ready" then {verdict: ($heading | verdict)}
    elif $heading | is_review_heading and is_ready_heading then
        ($lines[1:] | skip_blank) as $text |
        ([$text | stated_shas][0] // {}) as $stated |
        if ($heading | gives_other_verdict) or ($text | join("\n") | looks_like_review) then
            {problem: "has a Ready review that also holds another verdict or review heading, such as \"changes requested\", \"not ready\" or \"Re-review: Blocked\". Record it again without it, also when it is about an earlier review."}
        elif $stated == {} then
            {problem: "has a Ready review that does not state both full SHAs directly below its heading, as: Head `SHA`, base `SHA`."}
        elif (full_shas - [$stated[]] != []) or test("\\bhead\\W+\($stated.base)|\\bbase\\W+\($stated.head)"; "i") then
            {problem: "has a Ready review that names another full SHA, or its head and base the other way round. Record it again with only its own head and base in full, and shorten any other SHA."}
        else {verdict: "Ready"} + $stated
        end
    elif looks_like_review then
        {problem: "has a comment that looks like its latest review but is not in the form that counts for merging. Record the review again as docs/development-workflow.md describes."}
    else empty
    end;
# The reviews that decide about a merge, oldest first.
def merge_reviews: [.comments[] | select(has_write_access) | .body | merge_receipt];

# The lines outside code fences, with an empty line in place of each fence.
def unfenced:
    reduce lines[] as $line ({fence: null, lines: []};
        ($line | capture("^ {0,3}(?<mark>`{3,}|~{3,})(?<rest>.*)$") // null) as $mark |
        if .fence != null then
            .fence as $fence |
            if $mark != null and ($mark.mark | startswith($fence)) and ($mark.rest | test("^\\s*$")) then .fence = null else . end
        elif $mark != null and ($mark.mark[:1] == "~" or ($mark.rest | contains("`") | not)) then
            .fence = $mark.mark | .lines += [""]
        else .lines += [$line]
        end) | .lines;
def receipt:
    unfenced as $lines |
    ([$lines[] | select(test("^ {0,3}#{1,6}[ \t]"))][0] // "") as $heading |
    if $heading | is_review_heading then
        {verdict: ($heading | verdict)} + ([$lines | sha_pairs] | last // {})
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
