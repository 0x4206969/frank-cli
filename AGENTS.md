# Repository rule: Microsoft FreeHand prompt

**NEVER change or add to the Microsoft FreeHand base prompt.** Keep
`src/prompts/prompt.md` byte-for-byte identical to the pinned Microsoft original.
The only permitted substitutions are the existing `{transcript_path}` and
`{image_part}` placeholders.

Send the rendered prompt unchanged on every standard request, including interactive
turns, retries, and follow-ups. Never prepend or append instructions, inject
reminders as separate messages, or add this rule to the prompt itself. Keep UI
and progress reporting outside the prompt. Never weaken or bypass the checksum
or exact-request tests to accommodate a change.
