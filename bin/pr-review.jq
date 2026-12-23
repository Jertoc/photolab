# How bin/pr-status and bin/finish-pr read the reviews recorded on a PR.
#
# A review comment starts with a heading such as "## Fresh AI review — Ready"
# or "## Re-review after the CI failure — Changes requested", then states both
# full SHAs, as "Head `SHA`, base `SHA`" on one line, or as "- Head: `SHA`" with
# "- Base: `SHA`" on the very next line. Only the first heading line is read, and
# the verdict must end it after a dash or colon. A review heading with any other
# verdict, such as "Not ready", counts as not Ready. When a comment mentions
# several heads, the last head/base pair is the final one, in either form. A line
# that starts "Fresh review approved head `SHA` against live base `SHA`" also
# counts as Ready. Lines inside ``` code fences are ignored for every form.

# A line that holds only one of the two SHAs, such as "- Head: `SHA`".
def sha_line($name):
    capture("^\\s*(?:[-*+]\\s+)?\\**\($name)\\**:\\**\\s*`(?<\($name)>[0-9a-f]{40})`(?!.*[0-9a-f]{40})"; "i");
# The last head and base that belong together in an array of lines, or {}.
def shas:
    . as $lines |
    [range(length) as $i |
     ($lines[$i] | capture("\\bhead `(?<head>[0-9a-f]{40})`[^`]*base `(?<base>[0-9a-f]{40})`"; "gi")),
     (($lines[$i] | sha_line("head")) + ($lines[$i + 1] // "" | sha_line("base")))
    ] | last // {};
def unfenced_lines:
    reduce split("\n")[] as $line ({fence: false, lines: []};
        if $line | test("^\\s*```") then .fence = (.fence | not) | .lines += [""]
        elif .fence then .
        else .lines += [$line]
        end) | .lines;
def receipt:
    . as $body |
    ($body | unfenced_lines) as $lines |
    ([$lines[] | select(test("^#{1,6} "))][0] // "") as $heading |
    if $heading | test("(?i)\\breview\\b") then
        ($heading | capture("(?i)(?:\\s[—–-]|:)\\s*\\**\\s*(?<v>ready|changes requested)\\s*\\**\\s*$") // {v: ""}).v as $v |
        {verdict: (if ($heading | test("(?i)\\bnot\\W*ready")) then "Not Ready (unrecognized verdict)"
                   elif ($v | ascii_downcase) == "ready" then "Ready"
                   elif ($v | ascii_downcase) == "changes requested" then "Changes requested"
                   else "Not Ready (unrecognized verdict)"
                   end)}
        + ($lines | shas)
    else
        ([$lines[] | capture("^\\s*(?:>\\s*)?fresh review approved head `(?<head>[0-9a-f]{40})` against (?:live )?base `(?<base>[0-9a-f]{40})`"; "i")] | last // {}) as $approved |
        if $approved.head != null then $approved + {verdict: "Ready"} else empty end
    end;

# Anyone can comment on a public repository, so a review counts only when its
# author has write access. Both take the JSON of `gh pr view --json comments`.
def has_write_access: .authorAssociation | IN("OWNER", "MEMBER", "COLLABORATOR");
# The reviews that count, oldest first.
def reviews: [.comments[] | select(has_write_access) | .body | receipt];
# Who wrote the reviews that don't count, each account once.
def ignored_reviewers:
    [.comments[] | select(has_write_access | not) | select([.body | receipt] != [])
     | .author.login // "" | if . == "" then "an unknown account" else . end] | unique;
