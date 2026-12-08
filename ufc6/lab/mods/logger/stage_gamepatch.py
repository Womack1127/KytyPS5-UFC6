# Applies the cheat-file "log" entry to a copy of src/loader/gamePatch.cpp (CRLF kept).
# Usage: python -I stage_gamepatch.py <original gamePatch.cpp> <output>
import sys

s = open(sys.argv[1], 'rb').read().decode('ascii')
assert '\r\n' in s
s = s.replace('\r\n', '\n')


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:80]
    s = s.replace(old, new)


rep('#include "loader/elf.h"\n', '#include "loader/elf.h"\n#include "loader/modLog.h"\n')
rep('''	std::vector<std::string> mod_names;
	std::vector<uint64_t>    cave_pages;
};''', '''	std::vector<std::string> mod_names;
	std::vector<uint64_t>    cave_pages;
	// Read-only logging hooks from the mods' "log" arrays (see modLog.h). Their bytes are checked
	// like writes: writes[i] belongs to log_hooks[i].
	std::vector<ModLog::Hook> log_hooks;
	std::string               log_file;
};''')
rep('''	for (const auto& mod: root["mods"]) {
		if (!mod.value("enabled", true)) {
			continue;
		}
		const auto name = mod["name"].get<std::string>();
		plan->mod_names.push_back(name);
		for (const auto& entry: mod["memory"]) {''', '''	std::vector<Write> hook_checks;
	for (const auto& mod: root["mods"]) {
		if (!mod.value("enabled", true)) {
			continue;
		}
		const auto name = mod["name"].get<std::string>();
		plan->mod_names.push_back(name);
		if (mod.contains("log")) {
			plan->log_file = mod.value("log_file", plan->log_file);
			for (const auto& entry: mod["log"]) {
				ModLog::Hook hook;
				hook.name           = entry.value("name", std::string("?"));
				hook.source_address = std::stoull(entry["offset"].get<std::string>(), nullptr, 16);
				hook.mode           = entry.value("mode", std::string());
				hook.args           = entry.value("args", std::string());
				hook.ret            = entry.value("ret", false);
				const auto& mode    = hook.mode;
				if (!ParseBytes(entry["off"].get<std::string>(), &hook.moved) ||
				    hook.moved.size() < 5 || hook.args.size() > 6 ||
				    hook.args.find_first_not_of("iqpsSt") != std::string::npos ||
				    !(mode.empty() || mode == "once" || mode == "resp_open" ||
				      mode == "resp_set" || mode == "resp_send")) {
					return Fail(error, "invalid log hook " + hook.name);
				}
				Write check;
				check.source_address = hook.source_address;
				check.off            = hook.moved;
				check.on             = hook.moved;
				hook_checks.push_back(std::move(check));
				plan->log_hooks.push_back(std::move(hook));
			}
		}
		if (!mod.contains("memory")) {
			continue;
		}
		for (const auto& entry: mod["memory"]) {''')
rep('''			plan->writes.push_back(std::move(write));
		}
	}
	return true;
}''', '''			plan->writes.push_back(std::move(write));
		}
	}
	if (!plan->log_hooks.empty() && plan->log_file.empty()) {
		return Fail(error, "a mod with a log array needs a log_file");
	}
	// Ahead of the real writes, so a cheat that patches the same bytes wins (the hook is then skipped).
	plan->writes.insert(plan->writes.begin(), hook_checks.begin(), hook_checks.end());
	return true;
}''')
rep('''	for (const auto& name: g_pending_plan->mod_names) {
		::printf("Successfully applied cheat: %s\\n", name.c_str());
	}''', '''	for (const auto& name: g_pending_plan->mod_names) {
		::printf("Successfully applied cheat: %s\\n", name.c_str());
	}
	if (auto& hooks = g_pending_plan->log_hooks; !hooks.empty()) {
		for (size_t index = 0; index < hooks.size(); index++) {
			hooks[index].target_address = g_pending_plan->writes[index].target_address;
		}
		if (!ModLog::Install(std::move(hooks), g_pending_plan->log_file, program->base_vaddr,
		                     program->base_vaddr + program->mapped_size, &error)) {
			::printf("Game cheat: log hooks not installed: %s\\n", error.c_str());
		}
	}''')
rep('''void Clear() {
''', '''void Clear() {
	ModLog::Flush();
''')
open(sys.argv[2], 'wb').write(s.replace('\n', '\r\n').encode('ascii'))
