program PascalCheck;
{$R+}
(*$I+*)

const
  Last = 4;
  Mask = $00FF;
  Scale = 2.5E-1;

type
  TValues = array[1..Last] of Integer;

var
  Values: TValues;
  I, Total: Integer;
  Mean: Real;

function Twice(Value: Integer): Integer;
begin
  Twice := Value * 2
end;

begin
  { Both comment styles should hide keywords such as BEGIN and END. }
  Total := 0;
  (* Fill the array with even numbers,
     then calculate their total. *)
  FOR I := 1 TO Last DO
  begin
    Values[I] := Twice(I);
    Total := Total + Values[I]
  end;

  Mean := Total * Scale;
  if (Total >= Last) and (Total <= Mask) then
  begin
    WriteLn('It''s working.');
    WriteLn('Total: ', Total, '  Mean: ', Mean:0:2)
  end
  else
    WriteLn('Unexpected total.');
  WriteLn(#36, '00FF = ', Mask)
end.
