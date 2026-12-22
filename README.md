# WinTrack 3.0.0

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Platform: Windows](https://img.shields.io/badge/Platform-Windows%2010%2F11-0078D6.svg)](#getting-started)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](https://en.cppreference.com/w/cpp/20)
[![React](https://img.shields.io/badge/Frontend-React-61DAFB.svg)](https://react.dev/)

> A native Windows application usage analytics tool built with C++20, Win32, WebView2, React, and SQLite.

WinTrack tracks foreground application activity on Windows and turns usage data into meaningful analytics. It provides daily, weekly, and monthly reports, session timelines, activity heatmaps, per-application statistics, and usage controls.

Version 3.0.0 introduces a major architectural migration from Rust + Tauri to a **native C++20 and Win32 desktop application**, retaining the React + TypeScript frontend and SQLite persistence layer.

If you find WinTrack useful, consider giving it a ⭐ on GitHub.

---

## Screenshots

- **Dashboard** – at-a-glance usage summary and application statistics.

  ![Dashboard](src/assets/dashboard.png)

- **Hourly Heatmap** – understand when you're most active.

  ![Hourly Heatmap](src/assets/heatmap.png)

- **Weekly Analytics** – explore application usage trends.

  ![Weekly Analytics](src/assets/weekly.png)

- **Monthly Analytics** – review longer-term usage patterns.

  ![Monthly Analytics](src/assets/monthly.png)

- **App Breakdown** – inspect individual applications and configure usage controls.

  ![App Breakdown](src/assets/appbreakdown.png)

- **Timeline View** – chronological session-by-session breakdown.

  ![Timeline View](src/assets/timeline.png)

- **Export Center** – export usage data to CSV or JSON.

  ![Export Center](src/assets/export.png)

- **Settings** – configure application behavior and tracking preferences.

  ![Settings](src/assets/settings.png)

- **Soft Lock** – fullscreen warning when an application's daily limit is reached.

  ![Soft Lock](src/assets/softlock.png)

---

## Features

### Usage Tracking

- Real-time foreground application detection using Windows APIs.
- Process identification and application tracking.
- Browser Progressive Web App (PWA) identification.
- Support for identifying UWP/Microsoft Store applications.
- Local session history stored in SQLite.

### Analytics

- Daily, weekly, and monthly usage reports.
- Chronological application usage timeline.
- Hourly activity heatmap.
- Top application summaries.
- Average usage statistics.

### Application Controls

- Application categorization.
- Custom application display names.
- Ignore specific applications from tracking.
- Configure per-application daily usage limits.
- Recurring reminder notifications.
- Soft Lock warnings when configured limits are reached.

### Data Export

- Export application usage sessions to CSV or JSON.
- Select custom date ranges.
- Access usage records outside the application.

---

## Architecture

WinTrack 3.0.0 uses a native Windows architecture with a React frontend and a C++ backend.

The frontend communicates with the native backend through a JSON-based IPC bridge implemented using Microsoft WebView2.

### Technology Stack

| Component | Technology |
|---|---|
| Language | C++20 |
| Desktop Application | Win32 API |
| Web Runtime | Microsoft WebView2 |
| Frontend | React, TypeScript |
| Build Tool | Vite |
| Styling | Tailwind CSS |
| State Management | Zustand |
| Database | SQLite |
| JSON Handling | nlohmann/json |
| Build System | CMake |

### Project Structure

```text
WinTrack/
├── native/
│   ├── assets/          # Native application assets
│   ├── src/
│   │   ├── win/         # Win32 and WebView2 integration
│   │   ├── database.cpp # SQLite persistence
│   │   ├── tracker.cpp  # Application tracking
│   │   ├── commands.cpp # Native command handling
│   │   ├── ipc.cpp      # JSON IPC communication
│   │   ├── export.cpp   # Data export
│   │   └── soft_lock.cpp
│   ├── tests/           # Native backend tests
│   ├── tools/           # Development utilities
│   └── CMakeLists.txt
│
├── src/
│   ├── components/      # Reusable UI components
│   ├── pages/           # Application screens
│   ├── store/           # Zustand state management
│   ├── types/           # TypeScript definitions
│   └── utils/
│       ├── api.ts       # Frontend API
│       └── bridge.ts    # WebView2 IPC bridge
│
├── index.html
├── package.json
└── vite.config.ts
```

---

## Version 3.0.0 – Architecture Migration

Version 3.0.0 represents a substantial change to the application's underlying architecture.

| Previous Architecture | Version 3.0.0 |
|---|---|
| Rust backend | C++20 backend |
| Tauri v2 | Native Win32 application |
| Tauri IPC | WebView2 JSON IPC |
| Rust database layer | Native C++ SQLite layer |
| Tauri desktop runtime | Microsoft WebView2 |

The React and TypeScript frontend remains the presentation layer, while the native C++ application handles Windows integration, tracking, persistence, and desktop functionality.

The migration also retains the existing SQLite-based data model as a compatibility objective.

---

## Getting Started

### Prerequisites

- Windows 10 or Windows 11.
- Node.js and npm.
- CMake 3.20 or later.
- Visual Studio 2022 with C++ desktop development tools.
- Microsoft WebView2 SDK.
- SQLite3 development dependencies.
- nlohmann/json.
- Git.

Dependency installation and native build configuration are described in [`native/README.md`](native/README.md).

### Clone the Repository

```bash
git clone https://github.com/akito-x24/WinTrack.git
cd WinTrack
npm install
```

### Frontend Development

```bash
npm run dev
```

This starts the Vite development server and allows the React interface to be developed independently.

Native functionality requires the Windows desktop host and its configured WebView2 environment.

### Build the Frontend

```bash
npm run build
```

This runs TypeScript compilation and generates the production frontend bundle in `dist/`.

### Build the Native Application

Refer to [`native/README.md`](native/README.md) for CMake configuration, dependency setup, and native build instructions.

**Note:** The C++ migration is still undergoing Windows integration and end-to-end validation. Successful frontend compilation does not, by itself, establish that every native desktop feature has passed QA.

---

## Performance Snapshot

Measured using Windows Resource Monitor and Task Manager during normal use of the earlier WinTrack implementation:

- Approximately 5 MB private memory usage while idle.
- Up to approximately 64 MB working set, depending on application state.
- Below 0.2% CPU utilization during continuous background execution.
- 25+ users involved in real-world usage and feedback.

These are informal measurements from the earlier implementation, not controlled benchmarks of the C++ 3.0.0 release. Actual results will vary by system.

---

## Roadmap

- Complete Windows and WebView2 integration testing.
- Improve native application lifecycle and background execution.
- Further refine application and PWA detection.
- Improve analytics and usage reporting.
- Continue optimizing native resource consumption.
- Complete packaging and installer validation.

---

## Contributing

Contributions, bug reports, and suggestions are welcome.

1. Fork the repository.
2. Create a feature branch.
3. Make your changes.
4. Run the relevant frontend and native tests.
5. Submit a pull request.

Before submitting changes:

- Run `npm run build` for frontend validation.
- Run the native test suite where supported.
- Verify changes against the Windows desktop application.

---

## License

MIT License. See [LICENSE](LICENSE) for details.

---

**Built with:** C++20, Win32, Microsoft WebView2, React, TypeScript, and SQLite.