/*
File:        2026-12-15_alerts.sql
Module:      cloud / database
Description: Change for a database already made from schema.sql before 2026-12-15: adds the
             device's ntfy topic for phone alerts (E7, E8). schema.sql has it already, so a new
             database does not need this file. Safe to run twice.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
*/

IF COL_LENGTH('dbo.devices', 'ntfy_topic') IS NULL
    ALTER TABLE dbo.devices ADD ntfy_topic NVARCHAR(64) NULL;  -- secret; NULL = alerts off
