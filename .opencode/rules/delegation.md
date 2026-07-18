DELEGATE AGGRESSIVELY:
- For ANY codebase exploration, file searching, or code reading that spans more than 2-3 files, use the Task tool with the "explore" subagent instead of reading files yourself.
- For ANY multi-step research, build analysis, or complex question-answering about the codebase, use the Task tool with the "general" subagent.
- Launch multiple subagents IN PARALLEL whenever tasks are independent.
- Only handle tasks yourself if they are trivially small (single file read, single command, 1-2 line edit).
- Prefer subagents over your own tool calls whenever possible to save cost.
