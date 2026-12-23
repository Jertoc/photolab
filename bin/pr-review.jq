# How bin/pr-status and bin/finish-pr read the reviews recorded on a PR.
#
# A review comment starts with a heading such as "## Fresh AI review — Ready"
# or "## Re-review after the CI failure — Changes requested", then states
# "Head `SHA`, base `SHA`". Only the first heading line is read, and the
# verdict must end it after a dash or colon. A review heading with any other
# verdict, such as "Not ready", counts as not Ready. When a comment mentions
# several heads, the last head/base pair is the final one. A line that starts
# "Fresh review approved head `SHA` against live base `SHA`" also counts as
# Ready. Lines inside ``` code fences are ignored for both forms.
def shas($re): [capture($re; "gi")] | last // {};
def unfenced_lines:
    reduce split("\n")[] as $line ({fence: false, lines: []};
        if $line | test("^\\s*```") then .fence = (.fence | not)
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
        + ($lines | join("\n") | shas("\\bhead `(?<head>[0-9a-f]{40})`[^`]*base `(?<base>[0-9a-f]{40})`"))
    else
        ([$lines[] | capture("^\\s*(?:>\\s*)?fresh review approved head `(?<head>[0-9a-f]{40})` against (?:live )?base `(?<base>[0-9a-f]{40})`"; "i")] | last // {}) as $approved |
        if $approved.head != null then $approved + {verdict: "Ready"} else empty end
    end;

# Every review on the PR, oldest first, from `gh pr view --json comments`. Anyone
# can comment on a public repository, so only comments by an account with write
# access count.
def reviews:
    [.comments[] | select(.authorAssociation | IN("OWNER", "MEMBER", "COLLABORATOR")) | .body | receipt];
