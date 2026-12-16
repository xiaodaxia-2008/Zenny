//! SQLite recognition history, ported from `src/core/recognition_history.cpp`.
//!
//! Schema and queries match the C++ implementation so an existing
//! `history.db` keeps working unchanged:
//! `recognitions(id INTEGER PRIMARY KEY AUTOINCREMENT, text, created_at)`.

use std::path::Path;
use std::time::Duration;

use rusqlite::{Connection, ToSql, params, params_from_iter};

/// One row of the recognition history.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HistoryEntry {
    pub id: i64,
    pub text: String,
    pub created_at: String,
}

/// History errors keep SQLite's message, which the HTTP API forwards.
#[derive(Debug, thiserror::Error)]
pub enum HistoryError {
    #[error("{0}")]
    Message(String),
    #[error(transparent)]
    Sqlite(#[from] rusqlite::Error),
}

/// Thread-confined handle; wrap it in a `Mutex` to share it across workers.
pub struct RecognitionHistory {
    connection: Connection,
}

impl RecognitionHistory {
    /// Opens (and creates) the database, the table and a 5 second busy timeout.
    pub fn open(path: &Path) -> Result<Self, HistoryError> {
        if let Some(parent) = path.parent()
            && !parent.as_os_str().is_empty()
        {
            std::fs::create_dir_all(parent)
                .map_err(|error| HistoryError::Message(error.to_string()))?;
        }
        let connection = Connection::open(path)?;
        connection.busy_timeout(Duration::from_millis(5000))?;
        connection.execute_batch(
            "CREATE TABLE IF NOT EXISTS recognitions (id INTEGER PRIMARY KEY \
             AUTOINCREMENT, text TEXT NOT NULL, created_at TEXT NOT NULL)",
        )?;
        Ok(Self { connection })
    }

    pub fn add(&self, text: &str, created_at: &str) -> Result<(), HistoryError> {
        self.connection.execute(
            "INSERT INTO recognitions (text, created_at) VALUES (?1, ?2)",
            params![text, created_at],
        )?;
        Ok(())
    }

    pub fn update(&self, id: i64, text: &str) -> Result<(), HistoryError> {
        self.connection.execute(
            "UPDATE recognitions SET text = ?1 WHERE id = ?2",
            params![text, id],
        )?;
        Ok(())
    }

    pub fn remove(&self, id: i64) -> Result<(), HistoryError> {
        self.connection
            .execute("DELETE FROM recognitions WHERE id = ?1", params![id])?;
        Ok(())
    }

    pub fn clear(&self) -> Result<(), HistoryError> {
        self.connection.execute("DELETE FROM recognitions", [])?;
        Ok(())
    }

    /// Newest first, optionally filtered by a case-insensitive substring.
    pub fn search(
        &self,
        query: &str,
        offset: i64,
        limit: i64,
    ) -> Result<Vec<HistoryEntry>, HistoryError> {
        if offset < 0 || limit <= 0 {
            return Err(HistoryError::Message(
                "Invalid history pagination".to_owned(),
            ));
        }
        let sql = if query.is_empty() {
            "SELECT id, text, created_at FROM recognitions ORDER BY id DESC \
             LIMIT ?1 OFFSET ?2"
        } else {
            "SELECT id, text, created_at FROM recognitions \
             WHERE instr(lower(text), lower(?3)) > 0 ORDER BY id DESC \
             LIMIT ?1 OFFSET ?2"
        };
        let mut statement = self.connection.prepare(sql)?;
        let mut values: Vec<&dyn ToSql> = vec![&limit, &offset];
        if !query.is_empty() {
            values.push(&query);
        }
        let mut rows = statement.query(params_from_iter(values))?;
        let mut entries = Vec::new();
        while let Some(row) = rows.next()? {
            entries.push(HistoryEntry {
                id: row.get(0)?,
                text: row.get(1)?,
                created_at: row.get(2)?,
            });
        }
        Ok(entries)
    }
}

#[cfg(test)]
mod tests {
    use tempfile::TempDir;

    use super::RecognitionHistory;

    #[test]
    fn stores_searches_and_edits_entries() {
        let dir = TempDir::new().unwrap();
        let history = RecognitionHistory::open(&dir.path().join("nested/history.db")).unwrap();
        history.add("hello world", "2025-01-01T00:00:00Z").unwrap();
        history.add("second entry", "2025-01-02T00:00:00Z").unwrap();

        let all = history.search("", 0, 10).unwrap();
        assert_eq!(all.len(), 2);
        assert_eq!(all[0].text, "second entry");

        let filtered = history.search("HELLO", 0, 10).unwrap();
        assert_eq!(filtered.len(), 1);
        assert_eq!(filtered[0].text, "hello world");

        history.update(filtered[0].id, "hello rust").unwrap();
        assert_eq!(history.search("rust", 0, 10).unwrap().len(), 1);

        history.remove(all[0].id).unwrap();
        assert_eq!(history.search("", 0, 10).unwrap().len(), 1);

        history.clear().unwrap();
        assert!(history.search("", 0, 10).unwrap().is_empty());
        assert!(history.search("", -1, 10).is_err());
        assert!(history.search("", 0, 0).is_err());
    }
}
