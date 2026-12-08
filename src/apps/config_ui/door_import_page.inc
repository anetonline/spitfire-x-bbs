unsigned door_import_append_number(const app::DoorCatalog& catalog, app::DoorMenuId menu) {
    unsigned last{};
    for (const auto& entry : catalog.entries) {
        if (entry.menu == menu) last = std::max(last, static_cast<unsigned>(entry.number));
    }
    return last < 99 ? last + 1 : 0;
}

const app::DoorDefinition* door_already_configured(State& s, const std::filesystem::path& folder) {
    const auto selected = folder.is_absolute() ? folder : s.root / folder;
    for (const auto& item : s.doors.catalog->doors) {
        if (item.kind != app::DoorExecutionKind::local) continue;
        auto other = std::filesystem::u8path(item.program.startup_directory);
        if (!other.is_absolute()) other = s.root / other;
        std::error_code error;
        if (std::filesystem::equivalent(selected, other, error)) return &item;
    }
    return nullptr;
}

std::filesystem::path door_pick_game_folder(State& s) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return {};
    struct ReleaseCom { ~ReleaseCom() { CoUninitialize(); } } release_com;
    IFileDialog* raw{};
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&raw)))) return {};
    const std::unique_ptr<IFileDialog, void(*)(IFileDialog*)> dialog(raw, [](IFileDialog* value) { value->Release(); });
    DWORD options{};
    if (FAILED(raw->GetOptions(&options)) ||
        FAILED(raw->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_DONTADDTORECENT | FOS_NOCHANGEDIR))) return {};
    raw->SetTitle(L"Browse for one unpacked DOS Door game folder");
    const auto initial = s.root / L"doors";
    IShellItem* start{};
    if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
        raw->SetFolder(start);
        start->Release();
    }
    if (FAILED(raw->Show(s.window))) return {};
    IShellItem* chosen{};
    if (FAILED(raw->GetResult(&chosen))) return {};
    PWSTR name{};
    std::filesystem::path folder;
    if (SUCCEEDED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &name))) folder = name;
    CoTaskMemFree(name);
    chosen->Release();
    return folder;
}

int door_import_prompt(State& s, const wchar_t* heading, const std::wstring& details,
                       const TASKDIALOG_BUTTON* buttons, UINT count) {
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = s.window;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = L"Import Door Settings";
    dialog.pszMainInstruction = heading;
    dialog.pszContent = details.c_str();
    dialog.cButtons = count;
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDCANCEL;
    int picked{};
    return SUCCEEDED(TaskDialogIndirect(&dialog, &picked, nullptr, nullptr)) ? picked : IDCANCEL;
}

void door_import_choose_menu(State& s, const app::DoorMenuEntry& entry,
                             std::optional<app::DoorDefinition> draft, const std::wstring& note,
                             bool unverified = false) {
    auto& d = s.doors;
    const auto back = d.view == DoorPage::import_recipes ? d.back_view : d.view;
    door_begin_destination(s, entry, back);
    d.import_destination = true;
    d.import_unverified = unverified;
    d.import_draft = std::move(draft);
    d.import_note = note;
    SendMessageW(d.destination, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    door_set(d.destination_number, "");
    SetWindowTextW(d.import_summary, note.c_str());
    door_show_view(s, DoorPage::destination);
    remember_page(s);
}

void door_import_existing(State& s, const app::DoorDefinition& item) {
    auto& d = s.doors;
    std::wstring placements;
    std::vector<app::DoorMenuId> menus;
    for (const auto& entry : d.catalog->entries) {
        if (entry.kind == app::DoorEntryKind::door && entry.target == item.id &&
            std::find(menus.begin(), menus.end(), entry.menu) == menus.end()) {
            menus.push_back(entry.menu);
            placements += L"\r\n" + door_menu_name(d, entry.menu);
        }
    }
    const auto label = utf8_to_wide(item.name);
    const TASKDIALOG_BUTTON actions[] = {{101, L"Open Existing Settings"}, {102, L"Show on Another Menu"}};
    const auto message = label + (placements.empty() ? L" is configured and not on a menu." : L" appears on:" + placements);
    const auto choice = door_import_prompt(s, L"This game folder is already configured", message, actions, 2);
    if (choice == 101) {
        d.door = item.id; d.entry = 0; d.place_new = false; d.edit_placement = false; d.return_view = d.view;
        load_door_fields(s); door_show_view(s, DoorPage::settings); remember_page(s); SetFocus(d.name);
    } else if (choice == 102) {
        door_import_choose_menu(s, {0, 0, app::DoorEntryKind::door, item.id, item.name, {}}, {}, label);
    }
}

void door_review_import(State& s, app::DoorDefinition item, const std::wstring& note, bool unverified = false) {
    const auto next = app::next_unused_door_id(*s.doors.catalog);
    if (!next) { door_problem(s, nullptr, L"There are already 999 configured Doors."); return; }
    item.id = *next;
    item.security_level = item.execution.level = 10;
    item.code = app::suggest_door_code(*s.doors.catalog, item.name, item.id);
    door_import_choose_menu(s, {}, std::move(item), note, unverified);
}

const sfx::config_ui::DoorImportRecipe* door_selected_recipe(const DoorEditorState& d) {
    const auto selected = SendMessageW(d.recipe_list, LB_GETCURSEL, 0, 0);
    if (selected < 0 || static_cast<std::size_t>(selected) >= d.recipes.size()) return nullptr;
    return &d.recipes[static_cast<std::size_t>(selected)];
}

void door_choose_recipe(State& s, std::vector<sfx::config_ui::DoorImportRecipe> recipes) {
    auto& d = s.doors;
    d.back_view = d.view;
    d.recipes = std::move(recipes);
    SendMessageW(d.recipe_list, LB_RESETCONTENT, 0, 0);
    for (const auto& recipe : d.recipes) {
        const auto label = utf8_to_wide(recipe.label);
        SendMessageW(d.recipe_list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    SetWindowTextW(d.recipe_detail, L"Select a recipe to see its command line.");
    SetWindowTextW(d.error, L"");
    door_show_view(s, DoorPage::import_recipes);
    remember_page(s);
    SetFocus(d.recipe_list);
}

void door_import_folder(State& s) {
    auto& d = s.doors;
    if (!d.catalog || d.pending || d.conflict || !resolve_dirty(s)) return;
    const auto folder = door_pick_game_folder(s);
    if (folder.empty()) return;
    if (const auto* item = door_already_configured(s, folder)) { door_import_existing(s, *item); return; }

    if (!app::next_unused_door_id(*d.catalog)) { door_problem(s, nullptr, L"There are already 999 configured Doors."); return; }
    auto match = sfx::config_ui::match_dos_door(s.root / L"Config" / L"door-catalog.json", folder);
    const auto note = utf8_to_wide(match.message);
    if (!match.settings) {
        const TASKDIALOG_BUTTON actions[] = {{101, L"Open Manual Setup"}, {102, L"Use Catalog Recipe\u2026"}};
        const auto choice = door_import_prompt(s, L"No catalog match", note, actions, match.recipes.empty() ? 1 : 2);
        if (choice == 102) { door_choose_recipe(s, std::move(match.recipes)); return; }
        if (choice != 101) return;
        match.settings.emplace();
        match.settings->enabled = true;
        match.settings->kind = app::DoorExecutionKind::local;
        match.settings->program.startup_directory = folder.u8string();
        match.settings->name = folder.filename().u8string();
        if (!app::valid_door_text(match.settings->name, 64)) match.settings->name = "DOS Door";
    }
    door_review_import(s, std::move(*match.settings), note);
}
