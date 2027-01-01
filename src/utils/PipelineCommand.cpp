#include"PipelineCommand.hpp"
#include"RunFolder.hpp"

#include<algorithm>
#include<charconv>
#include<cmath>
#include<optional>
#include<set>
#include<sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include<windows.h>
#endif

namespace lazuli {

	namespace {
		std::string trim(const std::string& s) {
			size_t begin = s.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos) {
				return "";
			}
			size_t end = s.find_last_not_of(" \t\r\n");
			return s.substr(begin, end - begin + 1);
		}

		std::string toLower(std::string s) {
			for (char& c : s) {
				if (c >= 'A' && c <= 'Z') {
					c = (char)(c - 'A' + 'a');
				}
			}
			return s;
		}

		std::vector<std::string> splitList(const std::string& s) {
			std::vector<std::string> out;
			std::string item;
			std::stringstream ss(s);
			while (std::getline(ss, item, ',')) {
				out.push_back(trim(item));
			}
			if (s.size() && s.back() == ',') {
				out.push_back("");
			}
			return out;
		}

		std::string joinList(const std::vector<std::string>& items) {
			std::string out;
			for (const std::string& item : items) {
				out += (out.empty() ? "" : ",") + item;
			}
			return out;
		}

		std::optional<double> asNumber(const std::string& text) {
			std::string s = trim(text);
			if (s.size() && s[0] == '+') {
				s.erase(0, 1);
			}
			double value = 0;
			auto result = std::from_chars(s.data(), s.data() + s.size(), value);
			if (s.empty() || result.ec != std::errc() || result.ptr != s.data() + s.size() || !std::isfinite(value)) {
				return std::nullopt;
			}
			return value;
		}

		bool isWholeNumber(const std::string& s) {
			std::string t = trim(s);
			return t.size() && t.size() < 7 && std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; })
				&& std::stoi(t) > 0;
		}

		//a path as typed or pasted: no quotes around it, backslashes, and no slash at the end
		std::string cleanPath(const std::string& typed) {
			std::string s = trim(typed);
			if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
				s = trim(s.substr(1, s.size() - 2));
			}
			std::replace(s.begin(), s.end(), '/', '\\');
			while (s.size() > 1 && s.back() == '\\' && !(s.size() == 3 && s[1] == ':')) {
				s.pop_back();
			}
			return s;
		}

		bool isFullPath(const std::string& path) {
			bool drive = path.size() >= 3 && path[1] == ':' && path[2] == '\\';
			bool network = path.size() > 2 && path[0] == '\\' && path[1] == '\\';
			return drive || network;
		}

		//FUSION2 tools receive their arguments in the computer's own character set, where other characters are lost
		bool survivesSystemCharacters(const std::string& utf8) {
			if (GetACP() == CP_UTF8) {
				return true;
			}
			std::wstring wide = pathFromUtf8(utf8).native();
			if (wide.empty()) {
				return true;
			}
			BOOL lost = FALSE;
			int size = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wide.data(), (int)wide.size(), nullptr, 0, nullptr, &lost);
			return size > 0 && !lost;
		}

		//whether pipeline treats this name as a flag. Names not in the tables are in neither list.
		bool isKnownFlag(const std::string& name) {
			const PipelineOptionSpec* spec = findPipelineOption(name);
			return spec && spec->kind == PipelineOptionKind::flag;
		}

		std::string checkValue(const PipelineOptionSpec& spec, const std::string& typed) {
			std::string value = trim(typed);
			switch (spec.kind) {
			case PipelineOptionKind::number:
				return asNumber(value) ? "" : spec.label + ": \"" + value + "\" is not a number.";
			case PipelineOptionKind::positive: {
				auto number = asNumber(value);
				return number && *number > 0 ? "" : spec.label + " must be a number above zero.";
			}
			case PipelineOptionKind::integer:
				return isWholeNumber(value) ? "" : spec.label + " must be a whole number above zero.";
			case PipelineOptionKind::numberList: {
				std::vector<std::string> items = splitList(value);
				for (const std::string& item : items) {
					if (!asNumber(item)) {
						return spec.label + " must be numbers with commas between them.";
					}
				}
				if (spec.listLength && items.size() != spec.listLength) {
					return spec.label + " needs " + std::to_string(spec.listLength) + " numbers.";
				}
				return "";
			}
			case PipelineOptionKind::choice:
				return std::find(spec.choices.begin(), spec.choices.end(), value) != spec.choices.end() ? "" :
					spec.label + " must be one of: " + joinList(spec.choices) + ".";
			default:
				return "";
			}
		}

		//without spaces around the commas, because pipeline does not remove them
		std::string cleanValue(const PipelineOptionSpec& spec, const std::string& typed) {
			return spec.kind == PipelineOptionKind::numberList ? joinList(splitList(typed)) : trim(typed);
		}
	}

	const PipelineStageSpec* findPipelineStage(const std::string& name)
	{
		for (const PipelineStageSpec& stage : pipelineStages()) {
			if (stage.name == name) {
				return &stage;
			}
		}
		return nullptr;
	}

	const PipelineOptionSpec* findPipelineOption(const std::string& name)
	{
		for (const auto* table : { &pipelineStageOptions(), &pipelineRunOptions() }) {
			for (const PipelineOptionSpec& option : *table) {
				if (option.name == name) {
					return &option;
				}
			}
		}
		return nullptr;
	}

	std::string pipelineProcessingFolder(const PipelineSettings& settings)
	{
		std::string chosen = cleanPath(settings.processingFolder);
		if (chosen.size()) {
			return chosen;
		}
		std::string output = cleanPath(settings.output);
		if (output.empty()) {
			return "";
		}
		return output + (output.back() == '\\' ? "" : "\\") + "_processing";
	}

	std::vector<PipelineOptionSpec> activeStageOptions(const std::vector<std::string>& stages)
	{
		std::set<std::string> read;
		for (const std::string& name : stages) {
			if (const PipelineStageSpec* stage = findPipelineStage(name)) {
				for (const PipelineStageOption& option : stage->options) {
					read.insert(option.name);
				}
			}
		}
		std::vector<PipelineOptionSpec> out;
		for (const PipelineOptionSpec& option : pipelineStageOptions()) {
			if (read.contains(option.name)) {
				out.push_back(option);
			}
		}
		return out;
	}

	std::string describeOptionDefault(const std::string& option, const std::vector<std::string>& stages)
	{
		std::vector<std::pair<std::string, std::string>> found;
		for (const std::string& name : stages) {
			if (const PipelineStageSpec* stage = findPipelineStage(name)) {
				for (const PipelineStageOption& o : stage->options) {
					if (o.name == option && o.defaultValue.size()) {
						found.emplace_back(name, o.defaultValue);
					}
				}
			}
		}
		if (found.empty()) {
			return "";
		}
		bool same = std::all_of(found.begin(), found.end(), [&](const auto& f) { return f.second == found[0].second; });
		if (same) {
			return found[0].second;
		}
		std::string out;
		for (const auto& f : found) {
			out += (out.empty() ? "" : ", ") + f.first + " " + f.second;
		}
		return out;
	}

	std::string checkStageChain(const std::vector<std::string>& stages, bool inputIsRaster)
	{
		if (stages.empty()) {
			return "Add at least one stage.";
		}
		std::vector<const PipelineStageSpec*> chain;
		std::set<std::string> seen;
		for (const std::string& name : stages) {
			const PipelineStageSpec* stage = findPipelineStage(name);
			if (!stage) {
				return "\"" + name + "\" is not a stage this version of Lazuli knows.";
			}
			if (!seen.insert(name).second) {
				return "\"" + name + "\" is in the chain twice. Its second result would replace the first.";
			}
			chain.push_back(stage);
		}
		if (inputIsRaster) {
			for (const PipelineStageSpec* stage : chain) {
				if (stage->reads != PipelineArtifact::raster) {
					return "The input is a raster, but \"" + stage->name + "\" reads points.";
				}
			}
			return "";
		}
		if (chain.front()->reads != PipelineArtifact::pointCloud) {
			return "\"" + chain.front()->name + "\" reads a raster, so it cannot be the first stage for point data.";
		}
		bool hasRaster = false;
		for (const PipelineStageSpec* stage : chain) {
			if (stage->reads == PipelineArtifact::raster && !hasRaster) {
				return "\"" + stage->name + "\" reads a raster, but no stage before it makes one.";
			}
			hasRaster = hasRaster || stage->makes == PipelineArtifact::raster;
		}
		return "";
	}

	PipelineProblems checkPipelineSettings(const PipelineSettings& settings, bool inputIsRaster)
	{
		PipelineProblems out;
		auto checkPath = [&](const std::string& typed, const std::string& label, bool required) {
			std::string path = cleanPath(typed);
			if (path.empty()) {
				if (required) {
					out.errors.push_back("Choose the " + label + ".");
				}
				return;
			}
			if (!isFullPath(path)) {
				out.errors.push_back("Give the full path of the " + label + ", starting with a drive letter or \\\\.");
			}
			if (!survivesSystemCharacters(path)) {
				out.warnings.push_back("The path of the " + label + " has characters that FUSION2 may not be able to read on this computer.");
			}
		};
		checkPath(settings.input, "input", true);
		checkPath(settings.output, "output folder", true);
		checkPath(settings.processingFolder, "processing folder", false);
		checkPath(settings.ground, "ground model", false);

		auto width = asNumber(settings.tileWidth);
		auto height = asNumber(settings.tileHeight);
		auto buffer = asNumber(settings.buffer);
		if (!width || !height || *width <= 0 || *height <= 0) {
			out.errors.push_back("Tile width and height must be numbers above zero.");
		}
		if (!buffer || *buffer < 0) {
			out.errors.push_back("Buffer must be zero or a number above zero.");
		}
		if (!isWholeNumber(settings.threads)) {
			out.errors.push_back("Threads must be a whole number above zero.");
		}

		std::string chainProblem = checkStageChain(settings.stages, inputIsRaster);
		if (chainProblem.size()) {
			out.errors.push_back(chainProblem);
		}

		auto checkOption = [&](const PipelineOptionSpec& spec) {
			auto it = settings.options.find(spec.name);
			if (it == settings.options.end() || trim(it->second).empty()) {
				return;
			}
			std::string problem = checkValue(spec, it->second);
			if (problem.size()) {
				out.errors.push_back(problem);
			}
		};
		for (const PipelineOptionSpec& spec : activeStageOptions(settings.stages)) {
			checkOption(spec);
		}
		for (const PipelineOptionSpec& spec : pipelineRunOptions()) {
			checkOption(spec);
		}

		//things pipeline accepts that usually are mistakes
		bool hasGroundStage = false;
		const bool hasGroundFile = cleanPath(settings.ground).size() > 0;
		for (const std::string& name : settings.stages) {
			const PipelineStageSpec* stage = findPipelineStage(name);
			if (!stage) {
				continue;
			}
			if (stage->usesGround && !hasGroundStage && !hasGroundFile) {
				out.warnings.push_back("\"" + name + "\" has no ground model, so its heights will be elevations. "
					"Choose a ground model, or put groundfilter before it.");
			}
			if (stage->usesGround && hasGroundStage && hasGroundFile) {
				out.warnings.push_back("\"" + name + "\" uses the ground model from groundfilter, not the one chosen above.");
			}
			hasGroundStage = hasGroundStage || stage->makesGround;
		}
		auto cellIt = settings.options.find("cellsize");
		auto cell = cellIt == settings.options.end() ? std::nullopt : asNumber(cellIt->second);
		if (cell && *cell > 0 && width && height) {
			for (double size : { *width, *height }) {
				double cells = size / *cell;
				if (size > 0 && std::abs(cells - std::round(cells)) > 1e-6) {
					out.warnings.push_back("The tile size is not a whole number of cells, so cells may not line up between tiles.");
					break;
				}
			}
		}
		return out;
	}

	bool pipelineInputIsRaster(const std::filesystem::path& input)
	{
		auto extension = [](const std::filesystem::path& p) { return toLower(pathToUtf8(p.extension())); };
		auto isRaster = [&](const std::filesystem::path& p) {
			std::string e = extension(p);
			return e == ".tif" || e == ".tiff" || e == ".vrt" || e == ".img" || e == ".asc" || e == ".dem";
		};
		std::error_code ec;
		if (!std::filesystem::is_directory(input, ec)) {
			return isRaster(input);
		}
		bool anyRaster = false;
		for (std::filesystem::directory_iterator it(input, ec), end; !ec && it != end; it.increment(ec)) {
			std::string e = extension(it->path());
			if (e == ".las" || e == ".laz") {
				return false;
			}
			anyRaster = anyRaster || isRaster(it->path());
		}
		return anyRaster;
	}

	std::vector<std::string> pipelineArguments(const PipelineSettings& settings, PipelineAction action)
	{
		std::vector<std::string> out;
		auto add = [&](const std::string& name, const std::string& value) {
			if (value.size()) {
				out.push_back("/" + name + ":" + value);
			}
		};
		auto addOption = [&](const PipelineOptionSpec& spec) {
			auto it = settings.options.find(spec.name);
			if (it == settings.options.end()) {
				return;
			}
			if (spec.kind == PipelineOptionKind::flag) {
				if (it->second == "true") {
					out.push_back("/" + spec.name);
				}
				return;
			}
			add(spec.name, cleanValue(spec, it->second));
		};

		add("pipeline", joinList(settings.stages));
		add("input", cleanPath(settings.input));
		add("output", cleanPath(settings.output));
		add("processingdir", cleanPath(settings.processingFolder));
		add("ground", cleanPath(settings.ground));
		add("tilesize", trim(settings.tileWidth) + "," + trim(settings.tileHeight));
		add("buffer", trim(settings.buffer));
		add("threads", trim(settings.threads));
		for (const PipelineOptionSpec& spec : activeStageOptions(settings.stages)) {
			addOption(spec);
		}
		for (const PipelineOptionSpec& spec : pipelineRunOptions()) {
			addOption(spec);
		}
		out.insert(out.end(), settings.extraArguments.begin(), settings.extraArguments.end());

		switch (action) {
		case PipelineAction::retryFailed: out.push_back("/retryfailed"); break;
		case PipelineAction::rebuild: out.push_back("/rebuild"); break;
		case PipelineAction::plan: out.push_back("/plan"); break;
		default: break;
		}
		return out;
	}

	std::string quoteWindowsArgument(const std::string& argument)
	{
		//The first characters need quotes for the program itself. The rest are quoted so that the same text
		//also survives being pasted into a Command Prompt.
		if (argument.size() && argument.find_first_of(" \t\n\v\"&|<>^()%!;") == std::string::npos) {
			return argument;
		}
		std::string out = "\"";
		size_t backslashes = 0;
		for (char c : argument) {
			if (c == '\\') {
				backslashes++;
				continue;
			}
			//backslashes are ordinary characters unless a quote follows them
			out.append(c == '"' ? backslashes * 2 + 1 : backslashes, '\\');
			out.push_back(c);
			backslashes = 0;
		}
		out.append(backslashes * 2, '\\');
		out.push_back('"');
		return out;
	}

	std::string windowsCommandLine(const std::string& program, const std::vector<std::string>& arguments)
	{
		std::string out = "\"" + program + "\"";
		for (const std::string& argument : arguments) {
			out += " " + quoteWindowsArgument(argument);
		}
		return out;
	}

	std::string powerShellCommandLine(const std::string& program, const std::vector<std::string>& arguments)
	{
		auto quote = [](const std::string& s) {
			std::string out = "'";
			for (char c : s) {
				out.append(c == '\'' ? 2 : 1, c);
			}
			return out + "'";
		};
		std::string out = "& " + quote(program);
		for (const std::string& argument : arguments) {
			out += " " + quote(argument);
		}
		return out;
	}

	PipelineSettings settingsFromArguments(const std::vector<std::string>& arguments)
	{
		PipelineSettings out;
		static const std::set<std::string> runOnce = { "rebuild", "retryfailed", "plan" };
		auto isName = [](const std::string& s) { return s.size() > 1 && (s[0] == '/' || s[0] == '-'); };

		for (size_t i = 0; i < arguments.size(); ++i) {
			const std::string& argument = arguments[i];
			if (!isName(argument)) {
				continue; //the program's own path, or a stray value
			}
			//the same three forms pipeline accepts: /name:value, --name=value, and -name value
			std::string rest = argument.substr(argument.rfind("--", 0) == 0 ? 2 : 1);
			size_t separator = rest.find_first_of(":=");
			std::string name = toLower(rest.substr(0, separator));
			std::string value = separator == std::string::npos ? "" : rest.substr(separator + 1);
			if (runOnce.contains(name)) {
				continue;
			}
			bool takesNext = value.empty() && !isKnownFlag(name) && name != "cleanup" &&
				i + 1 < arguments.size() && !isName(arguments[i + 1]);
			if (takesNext) {
				value = arguments[++i];
			}

			if (name == "pipeline" || name == "tool") {
				out.stages.clear();
				for (const std::string& stage : splitList(value)) {
					if (stage.size()) {
						out.stages.push_back(stage);
					}
				}
			}
			else if (name == "input") { out.input = value; }
			else if (name == "output") { out.output = value; }
			else if (name == "processingdir") { out.processingFolder = value; }
			else if (name == "ground") { out.ground = value; }
			else if (name == "buffer") { out.buffer = value; }
			else if (name == "threads") { out.threads = value; }
			else if (name == "toolsdir") {
				//the tools folder is chosen in Lazuli, and may differ from where the run was started
			}
			else if (name == "tilesize") {
				std::vector<std::string> sizes = splitList(value);
				out.tileWidth = sizes.size() ? sizes[0] : "";
				out.tileHeight = sizes.size() > 1 ? sizes[1] : out.tileWidth;
			}
			else if (findPipelineOption(name)) {
				out.options[name] = isKnownFlag(name) ? "true" : value;
			}
			else {
				out.extraArguments.push_back(value.empty() ? "/" + name : "/" + name + ":" + value);
			}
		}
		return out;
	}

	std::string pipelineSettingsToIni(const PipelineSettings& settings)
	{
		std::ostringstream out;
		out << "#Settings of Lazuli's FUSION2 Pipeline tab\n";
		auto line = [&](const std::string& key, const std::string& value) {
			if (value.find_first_of("\r\n") == std::string::npos) {
				out << key << "=" << value << "\n";
			}
		};
		line("tools", settings.toolsFolder);
		line("input", settings.input);
		line("output", settings.output);
		line("processing", settings.processingFolder);
		line("ground", settings.ground);
		line("tile-width", settings.tileWidth);
		line("tile-height", settings.tileHeight);
		line("buffer", settings.buffer);
		line("threads", settings.threads);
		line("stages", joinList(settings.stages));
		for (const auto& [name, value] : settings.options) {
			if (value.size()) {
				line("option." + name, value);
			}
		}
		for (const std::string& extra : settings.extraArguments) {
			line("extra", extra);
		}
		return out.str();
	}

	PipelineSettings pipelineSettingsFromIni(const std::string& text)
	{
		PipelineSettings out;
		std::stringstream ss(text);
		std::string line;
		while (std::getline(ss, line)) {
			if (line.size() && line.back() == '\r') {
				line.pop_back();
			}
			size_t equals = line.find('=');
			if (line.empty() || line[0] == '#' || equals == std::string::npos) {
				continue;
			}
			std::string key = line.substr(0, equals);
			std::string value = line.substr(equals + 1);
			if (key == "tools") { out.toolsFolder = value; }
			else if (key == "input") { out.input = value; }
			else if (key == "output") { out.output = value; }
			else if (key == "processing") { out.processingFolder = value; }
			else if (key == "ground") { out.ground = value; }
			else if (key == "tile-width") { out.tileWidth = value; }
			else if (key == "tile-height") { out.tileHeight = value; }
			else if (key == "buffer") { out.buffer = value; }
			else if (key == "threads") { out.threads = value; }
			else if (key == "stages") {
				for (const std::string& stage : splitList(value)) {
					if (stage.size()) {
						out.stages.push_back(stage);
					}
				}
			}
			else if (key == "extra") { out.extraArguments.push_back(value); }
			else if (key.rfind("option.", 0) == 0) { out.options[key.substr(7)] = value; }
		}
		return out;
	}
}
