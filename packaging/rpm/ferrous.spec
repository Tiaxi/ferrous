%{!?ferrous_version:%global ferrous_version 0.7.0}
%{!?ferrous_release:%global ferrous_release 0.local%{?dist}}
%{!?ferrous_license:%global ferrous_license GPL-3.0-or-later}
# scripts/build-rpm.sh passes the date of the packaged commit.
%{!?ferrous_changelog_date:%global ferrous_changelog_date %(LC_ALL=C date -u +"%%a %%b %%d %%Y")}

Name:           ferrous
Version:        %{ferrous_version}
Release:        %{ferrous_release}
Summary:        A fast, Linux-native desktop music player
License:        %{ferrous_license}
URL:            https://github.com/Tiaxi/ferrous
Source0:        %{name}-%{version}.tar.gz
# Crates from Cargo.lock, made with `cargo vendor` by scripts/build-rpm.sh, so
# that %%build needs no network access.
Source1:        %{name}-%{version}-vendor.tar.gz

BuildRequires:  cargo
BuildRequires:  cmake
BuildRequires:  gcc-c++
BuildRequires:  ninja-build
BuildRequires:  pkgconf-pkg-config
BuildRequires:  qt6-qtbase-devel
BuildRequires:  qt6-qtdeclarative-devel
BuildRequires:  rust
BuildRequires:  kf6-kirigami-devel
# The app's controls style and Breeze's icons: the UI tests draw in that
# style, with icons recoloured as Breeze's are.
BuildRequires:  kf6-qqc2-desktop-style
BuildRequires:  breeze-icon-theme
# Noto Sans, Plasma's font: the UI tests that pin the main window's heights
# at 10 and 24 pt measure its lines.
BuildRequires:  google-noto-sans-vf-fonts
# fc-match, with which a test checks that the tests' font configuration
# resolves the app's fonts as the system's does.
BuildRequires:  fontconfig
# KDE's key capture control for Configure Keyboard Shortcuts, which the UI
# tests load with the main window.
BuildRequires:  kf6-kdeclarative
# KI18n translates the interface; the tests extract the translation template
# and make a pseudo-translation with GNU gettext.
BuildRequires:  kf6-ki18n-devel
BuildRequires:  gettext
# The i18n tests run in en_US.UTF-8: under the C locale, gettext translates nothing.
BuildRequires:  glibc-langpack-en
# The Secret Service keyring links the system libdbus.
BuildRequires:  pkgconfig(dbus-1)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(gstreamer-1.0)
BuildRequires:  pkgconfig(gstreamer-app-1.0)
BuildRequires:  pkgconfig(gstreamer-audio-1.0) >= 1.26
BuildRequires:  pkgconfig(gstreamer-pbutils-1.0) >= 1.20
BuildRequires:  gstreamer1-plugins-base >= 1.26
# The UI tests that play through the GStreamer backend, as CI's do: the bad
# plugins' fakeaudiosink, which keeps to the clock; the good plugins' FLAC
# and WAV elements; and the libav plugin's AC-3 decoder (avdec_ac3), which
# %%check requires with FERROUS_TEST_REQUIRE_DECODERS rather than skip the
# test that plays AC-3.
BuildRequires:  gstreamer1-plugins-good
BuildRequires:  gstreamer1-plugins-bad-free
BuildRequires:  gstreamer1-plugin-libav
BuildRequires:  appstream
BuildRequires:  desktop-file-utils
# The release notes test reads AppStream XML using the Python standard library.
BuildRequires:  python3
# flock, which scripts/build-slot.sh and its test use.
BuildRequires:  util-linux-core
# dbus-daemon, with dbus-run-session, and dbus-send, which the tests start
# and check session buses of their own with.
BuildRequires:  dbus-daemon
BuildRequires:  dbus-tools

Requires:       qt6-qtbase
Requires:       qt6-qtdeclarative
Requires:       qt6-qtquickcontrols2
Requires:       kf6-kirigami
Requires:       kf6-ki18n
# The org.kde.desktop controls style, which Ferrous selects at startup; without
# it, for example outside Plasma, the main window fails to load.
Requires:       kf6-qqc2-desktop-style
# org.kde.kquickcontrols' KeySequenceItem, which Configure Keyboard Shortcuts
# captures keys with; the main window does not load without it.
Requires:       kf6-kdeclarative
Requires:       gstreamer1
Requires:       gstreamer1-plugins-base >= 1.26
Requires:       gstreamer1-plugins-good
Requires:       gstreamer1-plugins-bad-free
# ASF demuxer for WMA.
Recommends:     gstreamer1-plugins-ugly-free
# Decoders for AC-3, DTS, Monkey’s Audio and WMA, among others.
Recommends:     gstreamer1-plugin-libav

%description
Ferrous is a fast, Linux-native desktop music player with a Qt6/Kirigami
frontend and a Rust backend.

%prep
%autosetup -n %{name}-%{version} -a 1
mkdir -p .cargo
cat > .cargo/config.toml <<'EOF'
[source.crates-io]
replace-with = "vendored-sources"

[source.vendored-sources]
directory = "vendor"

[net]
offline = true
EOF

%build
# Warnings stay errors for developer and CI builds, but a newer distribution
# compiler must not fail the package build.
cmake -S ui -B ui/build -G Ninja \
    -DBUILD_TESTING=ON \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_INSTALL_PREFIX=%{_prefix} \
    -DFERROUS_WARNINGS_AS_ERRORS=OFF \
    -DFERROUS_CARGO_ARGS=--frozen
cmake --build ui/build --parallel %{?_smp_build_ncpus}

%install
DESTDIR=%{buildroot} cmake --install ui/build

%check
desktop-file-validate %{buildroot}%{_datadir}/applications/ferrous.desktop
appstreamcli validate --no-net %{buildroot}%{_metainfodir}/io.github.tiaxi.ferrous.metainfo.xml
# Keep the tests away from the builder's own settings, library, and caches.
# The tests run as many at a time as RPM's build job count, when it's set
# (ctest picks its own default otherwise), much as in CI: they
# mostly wait on animations and timers, so one at a time takes several times
# longer. Each test program gets directories of its own from the launcher,
# ui/tests/own_directories.sh, so the tests that run at once share none.
test_state="$(mktemp -d "$PWD/ui/build/test-state.XXXXXX")"
mkdir -p "${test_state}/tmp"
TMPDIR="${test_state}/tmp" \
XDG_CONFIG_HOME="${test_state}/config" \
XDG_DATA_HOME="${test_state}/data" \
XDG_CACHE_HOME="${test_state}/cache" \
FERROUS_TEST_REQUIRE_DECODERS=1 \
    ctest --test-dir ui/build --no-tests=error --output-on-failure --parallel %{?_smp_build_ncpus}
rm -rf "${test_state}"

%posttrans
update-desktop-database %{_datadir}/applications >/dev/null 2>&1 || :

%postun
update-desktop-database %{_datadir}/applications >/dev/null 2>&1 || :

%files
%license LICENSE
%doc README.md
%{_bindir}/ferrous
%{_datadir}/applications/ferrous.desktop
%{_datadir}/icons/hicolor/16x16/apps/ferrous.svg
%{_datadir}/icons/hicolor/16x16@2/apps/ferrous.svg
%{_datadir}/icons/hicolor/22x22/apps/ferrous.svg
%{_datadir}/icons/hicolor/22x22@2/apps/ferrous.svg
%{_datadir}/icons/hicolor/24x24/apps/ferrous.svg
%{_datadir}/icons/hicolor/32x32/apps/ferrous.svg
%{_datadir}/icons/hicolor/32x32@2/apps/ferrous.svg
%{_datadir}/icons/hicolor/36x36/apps/ferrous.svg
%{_datadir}/icons/hicolor/36x36@2/apps/ferrous.svg
%{_datadir}/icons/hicolor/48x48/apps/ferrous.svg
%{_datadir}/icons/hicolor/48x48@2/apps/ferrous.svg
%{_datadir}/icons/hicolor/64x64/apps/ferrous.svg
%{_datadir}/icons/hicolor/64x64@2/apps/ferrous.svg
%{_datadir}/icons/hicolor/128x128/apps/ferrous.svg
%{_datadir}/icons/hicolor/256x256/apps/ferrous.svg
%{_datadir}/icons/hicolor/scalable/apps/ferrous.svg
%{_metainfodir}/io.github.tiaxi.ferrous.metainfo.xml

%changelog
* %{ferrous_changelog_date} Ferrous contributors - %{version}-%{release}
- Package Ferrous %{version}; see %{url}/releases for changes
