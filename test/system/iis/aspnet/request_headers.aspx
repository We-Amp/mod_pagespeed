<%@ Page Language="C#" %>
<%-- SPDX-License-Identifier: Apache-2.0
     system/test_option_header_names.py: a page without a head that lists the
     request headers the application received. --%>
<%
    Response.ContentType = "text/html";
    Response.Write("<html><body><ul>\n");
    foreach (string name in Request.Headers.AllKeys) {
        Response.Write("<li>" + Server.HtmlEncode(name.ToLowerInvariant()) + "=" +
                       Server.HtmlEncode(Request.Headers[name]) + "</li>\n");
    }
    Response.Write("</ul></body></html>\n");
%>
