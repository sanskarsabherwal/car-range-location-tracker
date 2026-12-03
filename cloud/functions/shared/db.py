"""
File:        db.py
Module:      cloud / database
Description: Opens a connection to the Azure SQL database with a Microsoft Entra token, so no
             database password is stored anywhere. In Azure the token comes from the Function
             App's managed identity; on a laptop it comes from `az login`.
Author(s):   Evan Sipple
Created:     2026-12-03
Revision:    0.1, 2026-12-03, token-based pyodbc connection
"""

import os
import struct

import pyodbc
from azure.identity import DefaultAzureCredential

# Token audience for Azure SQL. Source: Microsoft, "Connect to Azure SQL with Microsoft Entra
# authentication" (scope https://database.windows.net/.default).
SQL_TOKEN_SCOPE = "https://database.windows.net/.default"

# pyodbc pre-connect attribute that takes an Entra access token. Source: Microsoft ODBC
# Driver for SQL Server docs, SQL_COPT_SS_ACCESS_TOKEN = 1256.
SQL_COPT_SS_ACCESS_TOKEN = 1256

# ODBC driver used when the SQL_ODBC_DRIVER setting is absent. Azure's Linux Python workers
# ship driver 18; a laptop may only have 17 (set SQL_ODBC_DRIVER in local.settings.json).
DEFAULT_ODBC_DRIVER = "ODBC Driver 18 for SQL Server"

# Seconds to wait for the server to accept a connection.
CONNECT_TIMEOUT_S = 30

# One credential for the whole worker process, so its token cache is reused between runs.
_credential = DefaultAzureCredential()


def _token_struct() -> bytes:
    """
    _token_struct: Gets an Entra access token for Azure SQL in the layout the ODBC driver
                   expects (4-byte little-endian length, then the UTF-16-LE token).
    returns:       packed token bytes
    raises:        azure.identity.CredentialUnavailableError / ClientAuthenticationError if no
                   identity is available (not logged in locally, or no managed identity)
    """
    token = _credential.get_token(SQL_TOKEN_SCOPE).token.encode("utf-16-le")
    return struct.pack(f"<I{len(token)}s", len(token), token)


def connect() -> pyodbc.Connection:
    """
    connect: Opens a new connection with autocommit off (the caller commits).
    returns: an open pyodbc.Connection
    raises:  KeyError if SQL_SERVER or SQL_DATABASE is not set; pyodbc.Error if the server
             refuses the connection (firewall, no database user for this identity, ...)
    """
    driver = os.environ.get("SQL_ODBC_DRIVER", DEFAULT_ODBC_DRIVER)
    conn_str = (
        f"Driver={{{driver}}};"
        f"Server=tcp:{os.environ['SQL_SERVER']},1433;"
        f"Database={os.environ['SQL_DATABASE']};"
        "Encrypt=yes;TrustServerCertificate=no;"
        f"Connection Timeout={CONNECT_TIMEOUT_S};"
    )
    return pyodbc.connect(conn_str, attrs_before={SQL_COPT_SS_ACCESS_TOKEN: _token_struct()},
                          autocommit=False)
