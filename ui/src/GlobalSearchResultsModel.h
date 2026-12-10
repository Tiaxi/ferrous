// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractListModel>
#include <QVariantMap>
#include <QVector>

#include <limits>

class GlobalSearchResultsModel : public QAbstractListModel {
    Q_OBJECT
    // The rows, notified as soon as they are inserted or removed. A view's
    // own count notifies only when the view next lays itself out, which a
    // height bound to that count can set off from within itself (#619).
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    struct SearchDisplayRow {
        QString matchDetail;
        QString kind;
        QString rowType;
        QString sectionTitle;
        float score{0.0f};
        QString label;
        QString artist;
        QString album;
        QString rootLabel;
        bool showRoot{false};
        QString genre;
        QString coverPath;
        QString coverUrl;
        QString artistKey;
        QString albumKey;
        QString sectionKey;
        QString trackKey;
        QString trackPath;
        int year{std::numeric_limits<int>::min()};
        int trackNumber{0};
        int count{0};
        float lengthSeconds{-1.0f};
        QString lengthText;
        // A "more" or "truncated" row: how many of its section's results
        // show; `count` is how many there are.
        int shownCount{0};

        bool operator==(const SearchDisplayRow &other) const {
            return matchDetail == other.matchDetail && kind == other.kind
                && rowType == other.rowType
                && sectionTitle == other.sectionTitle
                && score == other.score
                && label == other.label
                && artist == other.artist
                && album == other.album
                && rootLabel == other.rootLabel
                && showRoot == other.showRoot
                && genre == other.genre
                && coverPath == other.coverPath
                && coverUrl == other.coverUrl
                && artistKey == other.artistKey
                && albumKey == other.albumKey
                && sectionKey == other.sectionKey
                && trackKey == other.trackKey
                && trackPath == other.trackPath
                && year == other.year
                && trackNumber == other.trackNumber
                && count == other.count
                && lengthSeconds == other.lengthSeconds
                && lengthText == other.lengthText
                && shownCount == other.shownCount;
        }

        bool operator!=(const SearchDisplayRow &other) const {
            return !(*this == other);
        }

        bool equivalentForView(const SearchDisplayRow &other) const {
            return matchDetail == other.matchDetail && kind == other.kind
                && rowType == other.rowType
                && sectionTitle == other.sectionTitle
                && label == other.label
                && artist == other.artist
                && album == other.album
                && rootLabel == other.rootLabel
                && showRoot == other.showRoot
                && genre == other.genre
                && coverPath == other.coverPath
                && coverUrl == other.coverUrl
                && artistKey == other.artistKey
                && albumKey == other.albumKey
                && sectionKey == other.sectionKey
                && trackKey == other.trackKey
                && trackPath == other.trackPath
                && year == other.year
                && trackNumber == other.trackNumber
                && count == other.count
                && lengthSeconds == other.lengthSeconds
                && lengthText == other.lengthText
                && shownCount == other.shownCount;
        }
    };

    enum Role {
        MatchDetailRole = Qt::UserRole + 1,
        KindRole,
        RowTypeRole,
        SectionTitleRole,
        ScoreRole,
        LabelRole,
        ArtistRole,
        AlbumRole,
        RootLabelRole,
        GenreRole,
        CoverPathRole,
        CoverUrlRole,
        ArtistKeyRole,
        AlbumKeyRole,
        SectionKeyRole,
        TrackKeyRole,
        TrackPathRole,
        YearRole,
        TrackNumberRole,
        CountRole,
        LengthSecondsRole,
        LengthTextRole,
        DelegateTypeRole,
        ShowRootRole,
        ShownCountRole,
    };
    Q_ENUM(Role)

    explicit GlobalSearchResultsModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    // The most results of a type a search shows; see
    // BridgeClient::expandGlobalSearch.
    static constexpr int kMaxShownPerType = 2000;
    // The most results a section with another after it shows, so that
    // every section starts on the first screen (#1041).
    static constexpr int kFirstSectionRows = 5;

    // Shows the result rows of a search in sections, one per result type,
    // in the order of their best match. `totals` are how many artists,
    // albums and tracks the search found; a section that shows fewer ends
    // in a "more" row, or a "truncated" note when `canShowMore` is false.
    // A section with another after it shows its first kFirstSectionRows,
    // until showAllOf expands it. With `refresh`, the rows are those of the
    // query shown, searched again after the library changed (#1045): the
    // sections stay as expanded, and indexAfterRefresh finds where a row
    // went.
    void presentSearchRows(QVector<SearchDisplayRow> rows, const QVector<int> &totals = {},
                           bool canShowMore = false, bool refresh = false);
    // After a refresh, the row that was at `index` before it: the same
    // result, or where it was gone, the selectable row now in its place.
    // -1 for no row.
    Q_INVOKABLE int indexAfterRefresh(int index) const;
    // Whether the search found results of `rowType` ("artist", "album" or
    // "track"), or with no type of any, that it has yet to fetch.
    Q_INVOKABLE bool hasMoreToFetch(const QString &rowType) const;
    // Shows every result of `rowType`'s section: at once when the search
    // has them all, or else as the results with the rest arrive. With no
    // type, of every section.
    Q_INVOKABLE void showAllOf(const QString &rowType);
    // For a new query: its sections show their first results again. The
    // rows shown stay until its results arrive.
    Q_INVOKABLE void resetShownSections();
    Q_INVOKABLE QString highlightText(const QString &text, const QString &query) const;
    // `text` cut where the query's matches start and end: a list of
    // {text, match} maps, in order, that join to `text`.
    Q_INVOKABLE QVariantList highlightSegments(const QString &text, const QString &query) const;
    // As highlightSegments, for other lists that show what a query of the
    // same syntax matched, such as Find in Queue's.
    static QVariantList segmentsOf(const QString &text, const QString &query);
    // The rows, all at once: a palette's height follows their count, and
    // a first list that arrived in steps grew it over several frames. With
    // `keepPlace`, a view of them keeps its place however many change.
    void replaceRows(QVector<SearchDisplayRow> rows, bool keepPlace = false);

    int count() const { return rowCount(); }
    Q_INVOKABLE QVariantMap rowDataAt(int index) const;
    Q_INVOKABLE bool isSelectableIndex(int index) const;
    Q_INVOKABLE int nextSelectableIndex(int startIndex, int step, bool wrap) const;
    // The row of the `ordinal`th (from 0) result of `rowType`, or -1.
    Q_INVOKABLE int indexOfResult(const QString &rowType, int ordinal) const;

signals:
    // `refreshed`: the rows refresh those of the same query; see
    // presentSearchRows.
    void searchRowsChanged(bool refreshed);
    void countChanged();

private:
    void rebuildSearchRows(bool refresh = false);
    // Which characters of `text` the query matches.
    static QVector<bool> matchedCharacters(const QString &text, const QString &query);
    QVector<SearchDisplayRow> m_sourceSearchRows;
    QVector<int> m_sourceTotals;
    bool m_canShowMore{false};
    // The artists, albums and tracks sections expanded by showAllOf.
    bool m_showAll[3]{};
    // The sections that show all the rows they have.
    bool m_shownWhole[3]{};
    QVector<SearchDisplayRow> m_rows;
    // The identities of the rows before a refresh, for indexAfterRefresh.
    QStringList m_rowsBeforeRefresh;
};
