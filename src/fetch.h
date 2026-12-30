// SPDX-License-Identifier: GPL-3.0-or-later
// Fetching files from a Vita over the network. The file managers that people use there (VitaShell and others) can share its files by FTP.
// This only copies what's on it. A game's folder has to have been opened with "Open decrypted" there first, or what's copied is no use.
#pragma once
#include "adding.h"
#include <vector>

struct Remote { std::string name; bool folder = false; u64 size = 0; };
// The address is as the Vita shows it, such as 192.168.1.25:1337; the path is as in ux0:/app, or / for what drives there are. They throw an Error.
std::vector<Remote> vita_list(const std::string& address, const std::string& path);
// Copies a folder into data/fetched, from where add_game(data/fetched) takes it. What's come already is kept if it's stopped, and isn't fetched again.
// Answers how many files came; none means that they're all here already.
size_t vita_fetch(const std::string& address, const std::string& path, const std::string& data, Adding& progress);
