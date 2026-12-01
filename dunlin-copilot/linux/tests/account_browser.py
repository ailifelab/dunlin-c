#!/usr/bin/env python3
"""Owned default-HTTPS handler: simulates only the official browser boundary."""
import json,pathlib,sys,time,urllib.parse,urllib.request
root=pathlib.Path(sys.argv[1]);data=json.loads((root/'browser-fixture.json').read_text())
if data['kind']=='deepseek':
 request=data['redirect']+'?'+urllib.parse.urlencode(dict(state=data['state'],code='owned-code'))
 with urllib.request.urlopen(request,timeout=8) as response:
  assert response.status==200 and response.headers.get('Location') is None
  assert response.headers.get('Content-Security-Policy')=="default-src 'none'; frame-ancestors 'none'"
  body=response.read();assert b'Authorization complete.' in body and b'OWNED_LOGIN_TOKEN' not in body
else:
 (root/'browser-authorized').write_text('owned fixture')
(root/'browser-done').write_text('PASS owned default browser completion')
