# Stage 9 transaction and recovery design

Direct storage operations can write heap, index, and catalog pages independently. For example, inserting a row can dirty a heap page and split a B+ tree leaf. A crash between those writes can leave a row without its index entry. The buffer pool may also write a dirty victim during eviction, and allocating a page immediately extends the file. Stage 9 moves all of those effects behind one transaction boundary.

## Scope and promises

One process owns the database and its recovery files. It runs at most one active transaction and uses one transaction-backed pool at a time. The database and its sidecars stay together under the same pathname. The caller excludes concurrent writers and raw-page access while a transaction or recovery is active.

- `BEGIN` starts a transaction over the last committed image. Subsequent statements see that transaction's own catalog, heap, and index changes.
- `ROLLBACK` discards the transaction, including all reserved page IDs. The committed database file stays byte-for-byte unchanged.
- `COMMIT` makes the complete transaction durable. An acknowledged commit survives restart. If the process stops before acknowledgement, recovery can find the transaction committed or absent depending on whether the complete log was published. The outcome covers the whole transaction.
- SQL outside an explicit transaction uses one implicit transaction per statement. A statement failure aborts the entire active transaction, including earlier statements in an explicit block. This avoids requiring statement savepoints to unwind partially applied writes.
- EOF and `.exit` discard an open explicit transaction. A read-only transaction has no log to publish.

Transactions include catalog initialization for a new CLI database, table and index creation, and all row changes. The existing database page formats and CLI catalog root at page 0 carry forward. Applications using the existing low-level APIs keep their Stage 8 behavior until they opt into the transaction-backed path.

## Transaction-local pages

The transaction page store sits below the buffer pool. It owns a map from `PageId` to `std::array<std::uint8_t, PAGE_SIZE>` and a virtual page count. The array owns its bytes independently of a frame guard or a borrowed span. Reads check the map first and fall back to the last committed file. The pool counts and addresses virtual pages the same way it addresses disk pages today.

Both dirty eviction and explicit flush copy the latest image into the map. A transaction can therefore outgrow a one-frame pool, while its memory usage still grows with the number of distinct pages it changes. At commit, all guards must be released and the remaining dirty frames must be flushed into staging before collecting final images. End the transaction by destroying its pool and invalidating any borrowed views or table handles.

Page allocation reserves the next virtual ID and stages its zero-filled page. The heap's flush-before-directory update now flushes to staging, and B+ tree splits reserve pages through the same path. The log records the initial and final page counts as 64-bit values because a 32-bit page ID space has room for 2^32 pages. Each newly allocated ID has an image, and reservations form a contiguous suffix of the file. Rollback discards that suffix without a physical truncate.

## Commit and replay

Use one redo-only write-ahead log (WAL) per database path. Version 1 holds at most one pending transaction. This fits the single-writer design and lets each commit checkpoint before the next one begins. `BufferPoolManager::prepareWal()` requires all guards to be released, stages the remaining dirty frames, transfers their images to an owned `WalTransaction`, and seals the pool. A read-only transaction produces an empty page map and skips publication.

All integers are little-endian. A complete WAL has a 40-byte header, one 4,104-byte record for each changed page, and a 16-byte commit footer.

| Section | Byte offset within section | Field |
| --- | ---: | --- |
| Header | 0 | Four signature bytes `MDWL` |
| Header | 4 | 16-bit version (1) and 16 reserved zero bits |
| Header | 8 | Nonzero 64-bit transaction ID scoped to the session |
| Header | 16 | 64-bit initial database page count |
| Header | 24 | 64-bit final database page count |
| Header | 32 | 64-bit page record count |
| Page record | 0 | 32-bit payload length (4,096) |
| Page record | 4 | 32-bit page ID |
| Page record | 8 | Full 4,096-byte after-image |
| Commit footer | 0 | Four signature bytes `CMIT` |
| Commit footer | 4 | Repeated 64-bit transaction ID |
| Commit footer | 12 | IEEE CRC32 over every preceding byte, including the commit tag and ID |

The decoder requires the exact encoded length, strictly ascending unique page IDs below the final count, and an image for each ID in the newly allocated suffix. It rejects missing records, unknown versions, trailing bytes, and invalid checksums. Publication checks that the paired database is a regular file of the original length. It exclusively creates the temporary name and protects any existing published WAL.

Publish the WAL in the same directory as the database.

1. Write the complete WAL, including its commit marker, to `DATABASE.wal.tmp`. Sync that file.
2. Rename the temporary file to `DATABASE.wal`, then sync the parent directory. The directory sync makes the WAL name durable before any database write. A temporary file by itself is uncommitted.
3. Apply the after-images and final length to the database and sync it. Apply full images by absolute page ID. Reapplying the same images yields the same file.
4. Remove the WAL and sync the parent directory before the next transaction. Version 1 acknowledges commit after this checkpoint. A successful database sync before the removal makes either post-crash view of the WAL name safe.

On startup, recovery runs before constructing a pool or opening the catalog. It opens the underlying database file before normal page-alignment validation so an interrupted extension can be repaired. A published WAL requires its paired database file. Validate the entire published log and its page bounds before modifying any database bytes. A bad checksum, an invalid record, or an incomplete published log is an error that leaves the log available for diagnosis. An unpublished temporary file can be discarded. Apply every validated image, sync the repaired file, and retire the log using the same checkpoint ordering. A crash during replay leaves either the required WAL or the already synced database.

Before publication, rollback can discard staging and the temporary file. If an I/O error makes publication ambiguous or interrupts anything after publication, stop the session and require recovery on reopen. Report the commit outcome as unknown if success was never acknowledged. Continuing with a new transaction could overwrite the only record needed for recovery.

## Failure assumptions and verification

The target is a local POSIX filesystem with atomic same-directory rename and working file and directory `fsync` semantics. A crash can interrupt writes and tear a database page or leave a partial file extension. Previously synced data and directory entries survive according to those filesystem guarantees. The design assumes the database and WAL remain paired, and excludes external file modification, storage that falsely reports durability, and concurrent access. Checksums detect malformed log data within their coverage. Recovery can repair only pages represented by a validated WAL.

The staging and WAL tests exercise read-your-writes through eviction, discard of newly reserved pages, an indexed table with a B+ tree split in a one-frame pool, WAL format and corruption checks, and publication without database changes. The CLI and `sql::Session` recover before opening page zero. The session creates a fresh pool for each transaction and closes the disk handle before applying a committed WAL. A successful commit returns after checkpoint. Transaction IDs can restart at one in a new session because recovery retires any previous log before the next transaction starts.

The WAL tests terminate child processes before and after syncing the temporary WAL, after publication, during database writeback, after database sync, and on either side of the final directory sync. They interrupt replay itself, simulate a partially extended file, and compare complete file contents after repeated recovery. Session tests cover an indexed table spanning multiple pages, a failed multi-row update, explicit rollback, and restoring an indexed catalog from a published WAL. These tests simulate process termination and selected damaged files. Physical power loss and device faults remain outside the tested model.
