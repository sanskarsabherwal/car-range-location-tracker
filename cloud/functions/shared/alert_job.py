"""
File:        alert_job.py
Module:      cloud / notifications
Description: Sends the owner every alert not yet sent (MS2 E7, E8). Run by ingest right after
             it stores a theft alert, so the push goes out within seconds, and by the trips
             timer every 30 seconds, which sends low-range alerts and retries any that ntfy
             refused. Database access and sending come in as functions, so the tests run it
             against a fake database.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
"""

import logging
from datetime import datetime
from typing import Callable, Optional, Sequence

from shared import notify
from shared.ingest import Statement

logger = logging.getLogger(__name__)


def send_pending(query: Callable[[Statement], Sequence[Sequence]],
                 execute: Callable[[Statement], int],
                 commit: Callable[[], None],
                 now: datetime,
                 device_id: Optional[str] = None,
                 send: Callable[[str, notify.Notification], bool] = notify.send) -> int:
    """
    send_pending: Sends alerts not yet sent, oldest first.
    query:     runs a statement and returns its rows
    execute:   runs a statement and returns how many rows it changed
    commit:    commits the transaction
    now:       current time, naive UTC
    device_id: only this device's alerts, or every device's if None
    send:      posts one notification (notify.send; replaced in tests)
    returns:   number of alerts sent
    """
    sent = 0
    for row in query(notify.pending_alerts_sql(now, device_id)):
        alert = notify.PendingAlert(*row[:6], topic=row[6], threshold_mi=int(row[7]))
        # Claim first and commit, so another run sees it as taken
        if execute(notify.claim_sql(alert.alert_id, now)) != 1:
            continue
        commit()
        if send(alert.topic, notify.build(alert)):
            sent += 1
            logger.info("Sent %s alert %d for device %s", alert.alert_type, alert.alert_id,
                        alert.device_id)
        else:
            execute(notify.unclaim_sql(alert.alert_id))
            commit()
    return sent
