<%@ Page Language="C#" %>
<%
    // SPDX-License-Identifier: Apache-2.0
    // For system/test_csp_nonce.py: an application whose Content-Security-Policy
    // has a new nonce in each response, in its header or, with ?via=meta, in a
    // <meta> tag. ASCII only.
    string nonce = Guid.NewGuid().ToString("N");
    string policy = "script-src 'nonce-" + nonce + "'";
    string meta = "";
    Response.ContentType = "text/html";
    if (Request.QueryString["via"] == "meta") {
        meta = "<meta http-equiv=\"Content-Security-Policy\" content=\"" + policy + "\">";
    } else {
        Response.AppendHeader("Content-Security-Policy", policy);
    }
    Response.Write("<!DOCTYPE html><html><head>" + meta + "<title>t</title></head><body>"
        + "<script nonce=\"" + nonce + "\">window.own_script=1;</script>"
        + "<img src=\"/mod_pagespeed_example/images/Puzzle.jpg\"></body></html>");
%>
