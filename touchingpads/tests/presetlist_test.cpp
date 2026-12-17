// Which presets there are: built in, on the card, and from a project.
#include "core/SavedPlace.h"
#include "io/PresetList.h"
#include "tests/Check.h"
#include "tests/PresetFolder.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

using namespace touchingpads;

namespace {

std::vector<std::string> namesOf(const PresetList &list)
{
    std::vector<std::string> names;
    for (int i = 0; i < kPresetPositions && (i == 0 || list.at(i) != list.at(i - 1)); ++i)
        names.push_back(list.at(i)->name);
    return names;
}

using Names = std::vector<std::string>;
const Names kBuiltIn{"Peak", "Artemis", "Analog Four MKII", "Syntakt", "Typhon", "Digitone II", "Tonverk"};

std::vector<std::string> read(PresetList &list)
{
    std::vector<std::string> messages;
    list.readCard(messages);
    for (const std::string &m : messages)
        CHECK(m.size() < 200);  // a log line
    return messages;
}

bool tells(const std::vector<std::string> &messages, const std::string &a, const std::string &b)
{
    return std::any_of(messages.begin(), messages.end(),
                       [&](const std::string &m) { return m.find(a) != m.npos && m.find(b) != m.npos; });
}

void builtIn()
{
    std::set<std::string> files, inside;
    for (const auto &entry : std::filesystem::directory_iterator(PRESETS)) {
        std::ifstream in(entry.path(), std::ios::binary);
        files.insert({std::istreambuf_iterator<char>(in), {}});
    }
    for (const std::string_view text : builtInPresets())
        inside.emplace(text);
    CHECK(files.size() >= 7 && files == inside);  // every file, and byte for byte

    const PresetList list;
    CHECK(namesOf(list) == kBuiltIn);
    CHECK(list.at(0)->knobs.size() == 24);
    CHECK(list.at(6) == list.at(7) && list.at(6) == list.at(63) && list.at(6) == list.at(1000) && list.at(0) == list.at(-1));
}

void card()
{
    PresetList list;
    setenv("TOUCHINGPADS_PRESET_DIR", "/tmp/there-is-no-such-folder", 1);
    CHECK(read(list).empty() && namesOf(list) == kBuiltIn);

    const PresetFolder folder;
    CHECK(read(list).empty() && namesOf(list) == kBuiltIn);
    folder.write("b.txt", "name = Zebra\n");
    folder.write("C.TXT", "name = Apple\r\n");
    folder.write("a.txt", "name = Mine\n");
    folder.write("my artemis.txt", "name = ARTEMIS\npressure = cc 11\n");
    folder.write("z.txt", "name = mine\nbank = direct 4\n");
    folder.write("broken.txt", "name = Broken\nknob = A | cc 999 | 0-127\n");
    folder.write("big.txt", "name = Big\n#" + std::string(kMaxPresetBytes, 'x'));
    folder.write("._a.txt", "what a Mac leaves on a card");
    folder.write("notes.doc", "not a preset");
    folder.write(std::string(200, 'n') + ".txt", "name = X\n" + std::string(200, 'k') + "\n");
    std::filesystem::create_directory(folder.path + "/folder.txt");
    std::filesystem::create_symlink("/nowhere", folder.path + "/link.txt");
    const std::vector<std::string> messages = read(list);
    CHECK(namesOf(list) == (Names{"Peak", "ARTEMIS", "Analog Four MKII", "Syntakt", "Typhon", "Digitone II", "Tonverk",
                                   "Mine", "Zebra", "Apple"}));
    CHECK(list.at(1)->pressureCc == 11 && list.at(7)->bankKind == kBankNone);
    CHECK(messages.size() == 6);
    CHECK(tells(messages, "broken.txt", "line 2: '999'"));
    CHECK(tells(messages, "big.txt", "64 KiB"));
    CHECK(tells(messages, "z.txt", "a.txt"));
    CHECK(tells(messages, "nnnn", "line 2: "));
    CHECK(tells(messages, "folder.txt", "cannot be read") && tells(messages, "link.txt", "cannot be read"));
}

void tooMany()
{
    const PresetFolder folder;
    for (int i = 10; i < 80; ++i)  // 70 files
        folder.write("f" + std::to_string(i) + ".txt", "name = N" + std::to_string(i) + "\n");
    PresetList list;
    const std::vector<std::string> messages = read(list);
    CHECK(namesOf(list).size() == 64 && list.at(63)->name == "N66");
    CHECK(messages.size() == 2 && tells(messages, "6 ", "64") && tells(messages, "7 ", "64"));

    // A project's preset takes the last place, until another project comes.
    std::string error;
    CHECK(list.load("name = Stored\n", error) == 63 && list.at(63)->name == "Stored" && list.at(62)->name == "N65");
    CHECK(list.load("", error) == -1 && error.empty() && list.at(63)->name == "N66");
}

void fromProject()
{
    setenv("TOUCHINGPADS_PRESET_DIR", "/tmp/there-is-no-such-folder", 1);
    PresetList list;
    const PresetPtr artemis = list.at(1);
    std::string error;
    CHECK(list.load("name = artemis\npressure = cc 12\n", error) == 1 && error.empty());
    CHECK(list.at(1)->pressureCc == 12 && namesOf(list).size() == 7);
    CHECK(list.load("name = New\n", error) == 7 && namesOf(list).size() == 8);
    CHECK(list.at(1) == artemis);  // the other project's is gone
    CHECK(list.load("name = Newer\n", error) == 7 && namesOf(list).size() == 8 && list.at(7)->name == "Newer");
    CHECK(list.load(artemis->text, error) == 1 && list.at(1) == artemis);  // the same text: nothing new
    CHECK(list.load("name = Newer\nbad", error) == -1 && error.starts_with("line 2: ") && namesOf(list) == kBuiltIn);
}

} // namespace

int main()
{
    builtIn();
    card();
    tooMany();
    fromProject();
    printf("presetlist_test: %d failed\n", checkFailures);
    return checkExit();
}
